/* ============================================================
   PrismaFS - tui.c

   Copyright 2026 Goran B.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
   ============================================================ */

/*
 * prismafs-tui - ncurses session browser
 *
 * Since PrismaFS doesnt store central session registry, this TUI interface 
 * provides option to browse sessions from standard root directory that
 * has manifest, where default is ~/.local/share/prismafs/sessions,
 * which can be overriden with -d or PRISMAFS_SESSIONS_DIR, as well as
 * list every subdir that has its manifest.
 *
 */

#include "prismafs.h"
#include <ncurses.h>

#define MAX_SESSIONS 512

// main struct for TUI session browser
typedef struct {
    char dir[PATH_MAX];
    char manifest[PATH_MAX];
    char name[256];
    char created[32];
    char description[256];
    char mountpoint[PATH_MAX];
    char base_first[PATH_MAX];
    int  base_count;
    int  is_signed;
    int  mounted;
    off_t size;
    int  added, removed, modified, meta;
} session_t;

// to track what changed between session and base layer(s)
typedef struct {
    int added, removed, modified, meta;
} dcounts_t;

static session_t sessions[MAX_SESSIONS]; // array of scanned sessions
static int nsessions = 0; // num of valid scanned sessions
static int selected = 0; // index of current row (up/down/j/k)
static int scroll_off = 0; // index of 1st visible row in TUI
static char sessions_root[PATH_MAX]; // default: ~/.local/share/prismafs/sessions

static void draw(void);
static void scan_sessions(void);

/* HELPERS */

static void human_size(off_t bytes, char out[32])
{
    static const char *units[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int u = 0;

    // how many divisions = move next in units array
    while (v >= 1024.0 && u < 4) 
    {
        v /= 1024.0;
        u++;
    }

    if (u == 0) // if under 1024, still show bytes
        snprintf(out, 32, "%lld B", (long long)bytes);
    else // show size with unit (KB, MB, GB, etc)
        snprintf(out, 32, "%.1f %s", v, units[u]);
}

// total disk usage of dir tree, similar to du -s
// show session size in readable format via human_size()
static off_t du_dir(const char *path)
{
    off_t total = 0;
    DIR *dp = opendir(path);

    if (!dp)
        return 0;

    struct dirent *de;

    // loop every entry, skip . and ..
    while ((de = readdir(dp)) != NULL) 
    {
        if (strcmp(de -> d_name, ".") == 0 || strcmp(de -> d_name, "..") == 0)
            continue;

        char child[PATH_MAX];
        snprintf(child, sizeof(child), "%s/%s", path, de -> d_name);

        struct stat st;

        // lstat to check it doesn't follow symlinks, skip on fail
        if (lstat(child, &st) != 0)
            continue;

        // if is directory, recursing into to add to subtotal size
        if (S_ISDIR(st.st_mode))
            total += du_dir(child);
        else
            total += st.st_size;
    }

    closedir(dp);

    return total;
}

// check if path is live mountpoint 
// (known by diff ID of mounted FS vs parent dir)
// NOTE: only check some FS is mounted at path, its not final fact for prismafs live mount
static int is_mounted(const char *path)
{
    // path NULL or empty = not mounted 
    if (!path || path[0] == '\0')
        return 0;

    struct stat st, parent_st;

    // get device ID, not mounted on fail
    if ( stat(path, &st) != 0 )
        return 0;

    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s/..", path);

    // compare IDs
    if (stat(parent, &parent_st) != 0)
        return 0;

    return st.st_dev != parent_st.st_dev;
}

// read open file descriptor contents to string buffer with malloc
static char *slurp_fd(int fd)
{
    // jump to end of file to get size
    off_t sz = lseek(fd, 0, SEEK_END);

    // fail if above failed
    if (sz < 0)
        return NULL;

    // go back to start of file
    lseek(fd, 0, SEEK_SET);

    // malloc buffer for file with NULL terminator
    char *buf = malloc((size_t)sz + 1);

    if (!buf)
        return NULL;

    off_t total = 0;

    // loop now reading into buff
    while (total < sz) 
    {
        ssize_t n = read(fd, buf + total, (size_t)(sz - total));

        if (n <= 0)
            break;

        total += n;
    }

    buf[total] = '\0';

    return buf;
}

// run diff logic for session by calling diff_command() getting the outputs and summaries
// but without printing to ncurses screen
static char *capture_diff(const char *session_dir, dcounts_t *counts)
{
    counts -> added = counts -> removed = counts -> modified = counts -> meta = 0;

    char tmpl[] = "/tmp/prismafs-tui-XXXXXX";
    int fd = mkstemp(tmpl); // create unique tmp file

    if (fd < 0)
        return NULL;

    unlink(tmpl); // unlink so name removed from disk, fd valid until closed

    fflush(stdout);
    fflush(stderr);

    int saved_out = dup(STDOUT_FILENO);
    int saved_err = dup(STDERR_FILENO);

    // stdout and stderr to tmp file to save copies
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);

    char *diff_argv[] = { (char *)"prismafs-tui", (char *)"diff", (char *)session_dir };
    diff_command(3, diff_argv);

    fflush(stdout);
    fflush(stderr);

    dup2(saved_out, STDOUT_FILENO);
    dup2(saved_err, STDERR_FILENO);

    close(saved_out);
    close(saved_err);

    char *text = slurp_fd(fd);
    close(fd);

    if (!text)
        return NULL;

    char *line = text;

    // loop output txt by lines and parse into counts
    while (line && *line) 
    {
        char *nl = strchr(line, '\n'); //next newline
        size_t linelen = nl ? (size_t)(nl - line) : strlen(line);

        // only when not empty and not > 256 bytes
        if (linelen > 0 && linelen < 256) 
        {
            char one[256];
            memcpy(one, line, linelen); // copy line into one[256] buff
            one[linelen] = '\0';

            int a, r, m, me;

            // only true for summary line (all fields parsed)
            if ( sscanf(one, "%d added, %d removed, %d modified, %d permission/ownership change(s)",
                       &a, &r, &m, &me) == 4) 
            {
                counts -> added = a;
                counts -> removed = r;
                counts -> modified = m;
                counts -> meta = me;
            }
        }

        line = nl ? nl + 1 : NULL; // move to char after newline or NULL if no \n
    }

    return text;
}

// read session manifest .prismafs-session by lines and fill session_t struct
static void parse_manifest(session_t *s)
{
    FILE *f = fopen(s -> manifest, "r");

    if (!f)
        return;

    char line[PATH_MAX + 32];

    while ( fgets(line, sizeof(line), f) /*one line at time into local buff*/ ) 
    {
        size_t len = strlen(line);

        // manifest body, match prefix for line/field and copy into struct 
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';

        if (strncmp(line, "name ", 5) == 0)
            // copy name into s->name 
            snprintf(s -> name, sizeof(s -> name), "%s", line + 5);

        else if (strncmp(line, "created ", 8) == 0)
            snprintf(s -> created, sizeof(s -> created), "%s", line + 8);

        else if (strncmp(line, "description ", 12) == 0)
            snprintf(s -> description, sizeof(s -> description), "%s", line + 12);

        else if (strncmp(line, "mountpoint ", 11) == 0)
            snprintf(s -> mountpoint, sizeof(s -> mountpoint), "%s", line + 11);

        else if (strncmp(line, "base ", 5) == 0) 
        {
            if (s -> base_count == 0)
                snprintf(s -> base_first, sizeof(s -> base_first), "%s", line + 5);

            s -> base_count++;
        } else if (strncmp(line, "signature ", 10) == 0)
            s -> is_signed = 1;
    }

    fclose(f);
}

// called by qsort() to sort sessions array by name
static int cmp_session(const void *a, const void *b)
{
    const session_t *sa = a, *sb = b;

    return strcasecmp( sa -> name, sb -> name );
}

// scanner for session root dir, rebuilds session arr
static void scan_sessions(void)
{
    nsessions = 0;

    DIR *dp = opendir(sessions_root);

    if (!dp)
        return;

    struct dirent *de;

    // dir entries loop until nsessions reach MAX_SESSIONS 
    while ((de = readdir(dp)) != NULL && nsessions < MAX_SESSIONS) 
    {
        if ( strcmp(de -> d_name, ".") == 0 
           || strcmp(de -> d_name, "..") == 0)
            continue;

        char dirpath[PATH_MAX];

        // build full path to current session dir
        // concat entry name with session root
        snprintf(dirpath, sizeof(dirpath), "%s/%s", sessions_root, de -> d_name);

        struct stat st;

        // skip if not directory
        if ( stat(dirpath, &st) != 0 
           || !S_ISDIR(st.st_mode) )
            continue;

        char manifest[PATH_MAX];

        // build path to manifest for current dir (next to it, not inside)
        snprintf(manifest, sizeof(manifest), "%s/%s.prismafs-session", sessions_root, de -> d_name);

        // no manifest for session in dir, not tracked, skip
        if (access(manifest, F_OK) != 0)
            continue;

        session_t *s = &sessions[nsessions]; // pointer to session struct per arr element

        memset(s, 0, sizeof(*s)); // zero init struct
        // copy session dir path into s->dir
        snprintf(s -> dir, sizeof(s -> dir), "%s", dirpath);
        // manifest file path to s->manifest
        snprintf(s -> manifest, sizeof(s -> manifest), "%s", manifest);

        parse_manifest(s); // open and parse manifest from contents

        // after parsing, is something mounted there?
        s -> mounted = is_mounted(s -> mountpoint);

        // sum up size into s->size
        s -> size = du_dir(s -> dir);

        dcounts_t dc;
        char *full = capture_diff(s -> dir, &dc);

        free(full);

        // copy dir counts to session struct
        s -> added = dc.added;
        s -> removed = dc.removed;
        s -> modified = dc.modified;
        s -> meta = dc.meta;

        nsessions++;
    }

    closedir(dp);

    qsort(sessions, nsessions, sizeof(session_t), cmp_session);

    if (selected >= nsessions)
        selected = nsessions > 0 ? nsessions - 1 : 0;
}

/* MAIN SCREEN: */

static void draw(void)
{
    erase();

    int maxy, maxx;

    getmaxyx(stdscr, maxy, maxx); // for adjusting layout to terminal size

    attron(A_BOLD); //title bold

    // row 0, col 0
    mvprintw(  0
             , 0
             , "prismaFS TUI v%s - sessions root: %.*s"
             , PRISMAFS_VERSION
             , maxx > 32 ? maxx - 32 : maxx // truncate session root
             , sessions_root);

    attroff(A_BOLD);

    int list_top = 2; // list top starts 2 rows down
    int list_rows = maxy - list_top - 1; // last row help bar

    if (list_rows < 1)
        list_rows = 1;

    if (nsessions == 0) 
    {
        mvprintw( list_top
                , 0
                , "No sessions found under %s"
                , sessions_root
                );

        mvprintw( list_top + 1, 0
                , "Mount one there to see it here, for example:"
                );

        mvprintw( list_top + 2, 0
                , "  SESSION_LAYER_DIR=%s/myproject BASE_LAYER_DIRS=/ prismafs ~/mnt"
                , sessions_root
                );
    } 
      else 
    {
        /* SCROLLING
            scroll_off = idx of first visible row */
        // -----------------------------------------
        
        // if selected is above visible window, scroll up so its scroll_off = selected
        if (selected < scroll_off)
            scroll_off = selected;

        // if below window, scroll down
        if (selected >= scroll_off + list_rows)
            scroll_off = selected - list_rows + 1;

        // loop list_rows to show sessions
        for (int row = 0; row < list_rows; row++) 
        {
            int idx = scroll_off + row;

            if (idx >= nsessions)
                break;

            session_t *s = &sessions[idx];
            char sizebuf[32];
            human_size(s -> size, sizebuf);

            char line[320];

            snprintf( line
                    , sizeof(line)
                    , "%-2s %-20s %10s   +%-3d -%-3d ~%-3d chmod:%-3d %s"
                    , s -> mounted ? "M" : " "
                    , s -> name[0] ? s -> name : "(unnamed)"
                    , sizebuf
                    , s -> added
                    , s -> removed
                    , s -> modified
                    , s -> meta
                    , s -> is_signed ? "[signed]" : ""
                    );

            if (idx == selected)
                attron(A_REVERSE);

            mvprintw(list_top + row, 0, "%.*s", maxx - 1, line);

            if (idx == selected)
                attroff(A_REVERSE);
        }
    }

    attron(A_DIM);
    mvprintw(maxy - 1, 0, "%.*s", maxx - 1,
              "j/k or up/down: move   r: rescan   q: quit");
    attroff(A_DIM);

    refresh();
}

static void print_usage(FILE *out)
{
    fprintf( out, "Usage: prismafs-tui [-d <sessions-root>]\n"
                  "       prismafs-tui -v\n"
                  "       prismafs-tui -h\n"
            );
}

static void resolve_root(const char *explicit_root)
{
    // if user passed explicit_root means prismafs-tui -d <path> was run:
    if (explicit_root) 
    {
        // if leading tilde expand it, result into session_root
        if ( expand_tilde(explicit_root, sessions_root, sizeof(sessions_root) ) != 0
            || sessions_root[0] != '/') 
        {
            fprintf( stderr
                   , "prismafs-tui: sessions root path must be absolute, got '%s'\n"
                   , explicit_root);

            exit(1);
        }

        return; // return with set session_root via flag
    }

    // env var when explicit_root NULL (no -d was given)
    char *env_root = getenv("PRISMAFS_SESSIONS_DIR");

    // if set again tilde expansion and absolute path check
    if (env_root && env_root[0]) 
    {
        if ( expand_tilde(env_root, sessions_root, sizeof(sessions_root)) != 0
           || sessions_root[0] != '/') 
        {
            fprintf(stderr
                   , "prismafs-tui: PRISMAFS_SESSIONS_DIR path must be absolute, got '%s'\n"
                   , env_root
                   );

            exit(1);
        }

        return;
    }

    // no -d or env var set, default to HOME which must be set
    char *home = getenv("HOME");

    if (!home) 
    {
        fprintf(stderr, "prismafs-tui: HOME is not set\n");

        exit(1);
    }

    // build based on HOME
    snprintf(sessions_root, sizeof(sessions_root), "%s/.local/share/prismafs/sessions", home);
}

int main(int argc, char **argv)
{
    const char *explicit_root = NULL;

    // loop for arg passing
    for (int i = 1; i < argc; i++) 
    {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) 
        {
            explicit_root = argv[++i];
        } 
         else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "-V") == 0) 
        {
            printf("PrismaFS TUI Version: %s\n", PRISMAFS_VERSION);

            return 0;
        }
         else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) 
        {
            print_usage(stdout);

            return 0;
        } 
         else {
            print_usage(stderr);

            return 1;
        }
    }

    // SETUP

    resolve_root(explicit_root); // global session_root fill
    mkdir_p(sessions_root, 0755); // dir created if doesn't exist

    scan_sessions(); // initial scan

    // ncurses init
    initscr();
    noecho();
    cbreak();
    keypad(stdscr, TRUE);
    curs_set(0);

    // paint first screen once before input
    draw();

    int ch;

    // input loop
    while ((ch = getch()) != 'q' && ch != 27) 
    {
        switch (ch) {
        case KEY_UP:
        case 'k':
            if (selected > 0)
                selected--;
            break;

        case KEY_DOWN:
        case 'j':
            if (selected < nsessions - 1)
                selected++;
            break;

        case 'r':
            scan_sessions();
            break;

        default:
            break;
        }

        draw();
    }

    endwin();

    return 0;
}
