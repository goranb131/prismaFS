/* ============================================================
   PrismaFS - discard.c

   Copyright 2026 Goran B.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
   ============================================================ */

/*
 * "prismafs discard [-y] <session-dir>"
 *
 * Permanently delete session directory, same when answering "N" to
 * "keep this session?" in "prismafs shell"). Manifest from
 * <session-dir>.prismafs-session is retained, like with shell.c.
 * - prismafs-tui only tracks manifest files so would see disappearing session
 * when session dir is removed
 *
 * NOTES:
 * - session must be first unmounted 
 * - removes files on disk, doesn't unmount anything
 */

#include "prismafs.h"

static void print_discard_usage(FILE *out)
{
    fprintf(out, "Usage: prismafs discard [-y] <session-dir>\n");
}

// recursive delete. missing path is not an error. same helper
// also in shell.c and run.c.
static int rmrf(const char *path)
{
    struct stat st;

    if ( lstat(path, &st) != 0 )
        return 0;

    if ( !S_ISDIR(st.st_mode) )
        return unlink(path);

    DIR *dp = opendir(path);

    if (dp) 
    {
        struct dirent *de;

        while ((de = readdir(dp)) != NULL) 
        {
            if (strcmp(de -> d_name, ".") == 0 || strcmp(de -> d_name, "..") == 0)
                continue;

            char child[PATH_MAX];

            snprintf(child, sizeof(child), "%s/%s", path, de -> d_name);
            rmrf(child);
        }

        closedir(dp);
    }

    return rmdir(path);
}

int discard_command(int argc, char **argv)
{
    int i = 2;
    int assume_yes = 0;

    while (i < argc) 
    {
        if (strcmp(argv[i], "-y") == 0) 
        {
            assume_yes = 1;
            i++;

            continue;
        }

        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) 
        {
            print_discard_usage(stdout);

            return 0;
        }

        break;
    }

    if (i >= argc) 
    {
        print_discard_usage(stderr);

        return 1;
    }

    char session_dir[PATH_MAX];

    if (expand_tilde(argv[i], session_dir, sizeof(session_dir)) != 0
        || session_dir[0] != '/') 
    {
        fprintf(stderr, "prismafs discard: session dir must be absolute path, got '%s'\n", argv[i]);

        return 1;
    }

    // dont allow deleting "/" or resolved path thats empty
    size_t len = strlen(session_dir);

    while (len > 1 && session_dir[len - 1] == '/')
        session_dir[--len] = '\0';

    if (len == 0 || strcmp(session_dir, "/") == 0) 
    {
        fprintf(stderr, "prismafs discard: refusing to discard '%s'\n", session_dir);

        return 1;
    }

    struct stat st;

    if (stat(session_dir, &st) != 0) 
    {
        fprintf(stderr, "prismafs discard: '%s': %s\n", session_dir, strerror(errno));

        return 1;
    }

    if (!S_ISDIR(st.st_mode)) 
    {
        fprintf(stderr, "prismafs discard: '%s' is not a directory\n", session_dir);

        return 1;
    }

    if (!assume_yes) 
    {
        printf("Discard session '%s'? This permanently deletes it. [y/N] ", session_dir);
       
        fflush(stdout);

        char resp[16] = {0};

        if (!fgets(resp, sizeof(resp), stdin) || (resp[0] != 'y' && resp[0] != 'Y')) 
        {
            printf("Aborted.\n");

            return 0;
        }
    }

    rmrf(session_dir);

    printf("prismafs discard: session discarded (%s removed)\n", session_dir);

    return 0;
}
