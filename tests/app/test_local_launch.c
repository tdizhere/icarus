#include <stdio.h>
#include "local_launch.h"
#include "ui_control.h"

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
    {
        static const struct { const char *task; int expected; } apps[] = {
            {"open Chrome", 1}, {"please open Google Chrome", 1},
            {"  START the Chrome browser. ", 1}, {"launch Microsoft Edge", 1},
            {"open Notepad", 1}, {"open Calculator app", 1}, {"open Paint", 1},
            {"open Spotify", 1}, {"open Chrome and search", 0},
            {"open Chrome --incognito", 0}, {"open Chrome; calc", 0},
            {"open chrome.exe", 0}, {"open powershell", 0}, {"open C:\\Windows", 0},
            {"open Chrome & whoami", 0}, {NULL, 0}
        };
        for (i = 0; i < sizeof(apps) / sizeof(apps[0]); ++i) {
            int ok = ll_is_app_request(apps[i].task) == apps[i].expected;
            printf("[%s] supported app request %u\n", ok ? "PASS" : "FAIL", i);
            if (!ok) ++failed;
        }
    }
    {
        static const struct { const char *task; int expected; } clicks[] = {
            {"click Back", 1}, {"  CLICK on \"New tab\"  ", 1}, {"click 'Play'", 1},
            {"click", 0}, {"click on ", 0}, {"open Chrome", 0}, {"click A\nB", 0}, {NULL, 0}
        };
        wchar_t label[97];
        for (i = 0; i < sizeof(clicks) / sizeof(clicks[0]); ++i) {
            int ok = ui_parse_click_request(clicks[i].task, label) == clicks[i].expected;
            printf("[%s] click request %u\n", ok ? "PASS" : "FAIL", i);
            if (!ok) ++failed;
        }
    }
    return failed != 0;
}
