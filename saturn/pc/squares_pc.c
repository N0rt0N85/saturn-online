/*
 * squares_pc.c: the example's game without a screen, on a PC (netlink_pc.c), for run_tests.py. Each console moves its
 * square with a scripted pad; at the end it prints one line of JSON: what it played, how it ended, its final checksum.
 *
 *   squares_pc [--steps N] [--min N] [--max N] [--delay D] [--play-on] [--quit P S] [--stall P S] [--give-up F]
 *              [--share V] [--cheat] [--id ID] [--wait MS] [--hello-wait F]
 *
 * --quit P S: player P hangs up at step S. --stall P S: player P stops for 3 s at step S. --give-up F: np_waiting quits
 * after F fields of waiting. --share V: player 0 shares V with np_share. --cheat: this console moves faster (a desync).
 * --wait MS: starts that much later. --hello-wait F: np_hello_wait.
 * With --play-on, a player that left is played by a bot, the same on every console.
 */
#include "../netlink.h"
#include "../netplay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define sleep_ms(ms) Sleep(ms)
#else
#include <time.h>
static void sleep_ms(int ms)
{
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
#endif

static int give_up = -1;

static int idle(int state)
{
    (void)state;
    return 0;
}

static int waiting(int fields)
{
    return give_up >= 0 && fields >= give_up;
}

static unsigned char script(int player, int step)
{
    static const unsigned char dirs[6] = {1, 2, 4, 8, 1 | 8, 0};
    unsigned long h = (unsigned long)(player * 7919 + step / 12) * 2654435761ul;
    return dirs[(h >> 16) % 6];
}

int main(int argc, char **argv)
{
    int steps = 600, mn = 2, mx = 2, quit_p = -1, quit_s = -1, stall_p = -1, stall_s = -1, cheat = 0, share = 0;
    long share_v = 0;
    const char *id = "SQUARESPC";
    int x[NP_MAXP], y[NP_MAXP], p, r, i, fields = 1, played = 0;
    unsigned long sum = 0, h;
    unsigned char shared[4] = {0};
    char present[NP_MAXP + 1];

    for (i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--steps") && i + 1 < argc) steps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--min") && i + 1 < argc) mn = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max") && i + 1 < argc) mx = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--delay") && i + 1 < argc) np_delay = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--play-on")) np_play_on = 1;
        else if (!strcmp(argv[i], "--quit") && i + 2 < argc) { quit_p = atoi(argv[++i]); quit_s = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--stall") && i + 2 < argc) { stall_p = atoi(argv[++i]); stall_s = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--give-up") && i + 1 < argc) give_up = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--share") && i + 1 < argc) { share = 1; share_v = atol(argv[++i]); }
        else if (!strcmp(argv[i], "--cheat")) cheat = 1;
        else if (!strcmp(argv[i], "--id") && i + 1 < argc) id = argv[++i];
        else if (!strcmp(argv[i], "--wait") && i + 1 < argc) sleep_ms(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--hello-wait") && i + 1 < argc) np_hello_wait = atoi(argv[++i]);
        else { fprintf(stderr, "squares_pc: bad option %s\n", argv[i]); return 2; }
    }
    np_waiting = waiting;

    r = np_connect("199499", id, mn, mx, idle);
    if (r != 1)
    {
        printf("{\"connect\": %d, \"fail\": %d}\n", r, np_fail);
        return 0;
    }
    if (share)
    {
        for (i = 0; i < 4; i++)
            shared[i] = (unsigned char)(share_v >> (8 * i));
        if (!np_share(shared, 4))
            steps = 0;
    }
    for (p = 0; p < NP_MAXP; p++)
    {
        x[p] = -60 + 40 * p;
        y[p] = 0;
    }
    while (played < steps)
    {
        unsigned char rec[NP_REC_BYTES] = {0};
        if (np_local == quit_p && np_step_n == quit_s)
            break;
        if (np_local == stall_p && np_step_n == stall_s)
            sleep_ms(3000);
        rec[0] = script(np_local, np_step_n);
        fields = np_step(rec, 1);
        if (!fields)
            break;
        for (p = 0; p < np_players; p++)
        {
            unsigned char b = np_present(p) ? np_rec(p)[0] : script(100 + p, np_step_n);   /* a bot for a player gone */
            int d = (cheat ? 3 : 2) * fields;
            if (b & 1) y[p] -= d;
            if (b & 2) y[p] += d;
            if (b & 4) x[p] -= d;
            if (b & 8) x[p] += d;
            x[p] = x[p] < -150 ? -150 : x[p] > 150 ? 150 : x[p];
            y[p] = y[p] < -100 ? -100 : y[p] > 100 ? 100 : y[p];
        }
        h = 2166136261ul;
        for (p = 0; p < np_players; p++)
        {
            h = (h ^ (unsigned long)x[p]) * 16777619ul;
            h = (h ^ (unsigned long)y[p]) * 16777619ul;
        }
        sum = h & 0xfffffffful;
        if (np_sums_due())
            np_sums(&sum);
        played++;
    }
    for (p = 0; p < np_players; p++)
        present[p] = np_present(p) ? '1' : '0';
    present[np_players] = 0;
    share_v = (long)shared[0] | ((long)shared[1] << 8) | ((long)shared[2] << 16) | ((long)shared[3] << 24);
    printf("{\"connect\": 1, \"player\": %d, \"players\": %d, \"played\": %d, \"end\": %d, \"desync\": %d, "
           "\"checks\": %d, \"sum\": \"%08lx\", \"present\": \"%s\", \"share\": %ld, \"lost\": %d}\n",
           np_local, np_players, played, np_end, np_desync, np_sums_checked, sum, present, share_v, (int)nl_lost);
    fflush(stdout);
    np_stop();
    return 0;
}
