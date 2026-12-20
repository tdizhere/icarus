#include <stdio.h>
#include "local_launch.h"

int main(void)
{
    static const struct { const char *task; int expected; } cases[] = {
        {"open Spotify", 1}, {"  OPEN   Spotify. ", 1}, {"launch Spotify", 1},
        {"start Spotify", 1}, {"open Spotify application", 1},
        {"open Spotify and play music", 0}, {"open Spotify; whoami", 0},
        {"open Spotify --help", 0}, {"open Spotify.exe", 0}, {"", 0}, {NULL, 0}
    };
    unsigned i, failed = 0;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int ok = ll_is_spotify_request(cases[i].task) == cases[i].expected;
        printf("[%s] local launch request %u\n", ok ? "PASS" : "FAIL", i);
        if (!ok) ++failed;
    }
    return failed != 0;
}
