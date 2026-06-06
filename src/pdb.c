/*
 * pdb.c — Playback function for rekordbox tracks
 *
 * Implements pdb_play_track() to spawn mplayer for audio playback.
 */

#define _POSIX_C_SOURCE 200809L

#include "../include/pdb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

//
// Playback
//

int pdb_play_track(const char *USB_ROOT, const pdb_track_t *TRACK)
{
	if (!USB_ROOT || !TRACK || !TRACK->file_path) {
		fprintf(stderr, "pdb_play_track: invalid arguments\n");
		return -1;
	}

	char FULL_PATH[8192];
	size_t ROOT_LEN = strlen(USB_ROOT);
	size_t FILE_LEN = strlen(TRACK->file_path);

	if (ROOT_LEN == 0 || FILE_LEN == 0 || ROOT_LEN + FILE_LEN >= sizeof(FULL_PATH)) {
		fprintf(stderr, "pdb_play_track: path too long\n");
		return -1;
	}

	memcpy(FULL_PATH, USB_ROOT, ROOT_LEN);

	if (FULL_PATH[ROOT_LEN - 1] == '/')
		ROOT_LEN--;

	memcpy(FULL_PATH + ROOT_LEN, TRACK->file_path, FILE_LEN + 1);

	if (access(FULL_PATH, R_OK) != 0) {
		fprintf(stderr, "pdb_play_track: cannot access '%s'\n", FULL_PATH);
		return -1;
	}

	printf("Playing: %s\n", TRACK->title ? TRACK->title : "(untitled)");
	printf("File:    %s\n", FULL_PATH);

	pid_t PID = fork();

	if (PID == -1) {
		perror("fork");
		return -1;
	}

	if (PID == 0) {
		execlp("mplayer", "mplayer", "-quiet", FULL_PATH, (char *)NULL);
		perror("execlp: mplayer");
		_exit(127);
	}

	int STATUS;

	if (waitpid(PID, &STATUS, 0) == -1) {
		perror("waitpid");
		return -1;
	}

	if (WIFEXITED(STATUS) && WEXITSTATUS(STATUS) == 0)
		return 0;

	fprintf(stderr, "mplayer exited with status %d\n", WEXITSTATUS(STATUS));
	return -1;
}
