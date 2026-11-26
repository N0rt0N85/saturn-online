/*
 * Squares: the smallest online game for saturn-online, with Jo Engine. Each console moves its own square with the D-pad;
 * both consoles run the same game from the inputs that travel (netplay.h).
 *
 * The rule that makes it work: the game state (the squares) only changes from np_rec(), never from the local pad, and
 * only by the number of fields np_step() returns. Where the squares start comes from player 0, through np_share().
 * The input delay is the relay's choice (np_delay 0), and your own square is drawn ahead of the state from np_ahead(): it
 * answers the pad at once, with nothing guessed.
 */
#include <jo/jo.h>
#include "../netlink.h"
#include "../netplay.h"

#ifndef EXAMPLE_NUMBER
#define EXAMPLE_NUMBER  "199499"        /* a placeholder: your relay's code on a DreamPi (README.md); Mednafen takes any */
#endif
#define EXAMPLE_GAME_ID "SQUARES1"      /* the relay only matches this id: change it when the game's logic changes */
#ifndef EXAMPLE_AUTO
#define EXAMPLE_AUTO    0               /* 1: a test console that calls by itself and plays a scripted pad */
#endif
#ifndef EXAMPLE_LINK
#define EXAMPLE_LINK    1               /* the link an EXAMPLE_AUTO disc uses: 1 NetLink, 2 link cable, 3 USB cartridge,
                                           4 serial port to a PC (a disc for players offers all four on its title) */
#endif

#define REC_UP    1                     /* rec[0]: the D-pad */
#define REC_DOWN  2
#define REC_LEFT  4
#define REC_RIGHT 8
#define SPEED     2                     /* pixels per field */

static enum { TITLE, PLAYING, MESSAGE } state = TITLE;
static int use_link;                    /* EXAMPLE_LINK's values */
static const char *message;
static int wait_fields;                 /* on the title (EXAMPLE_AUTO) or the message */
static int square_x[NP_MAXP], square_y[NP_MAXP];
static int sprite_square[NP_MAXP], sprite_you;
static unsigned long last_fields;

/* a text row of the 40, centered */
static void line(int row, const char *s)
{
    char b[41];
    int n = 0, x, i;
    while (s[n] && n < 40)
        n++;
    x = (40 - n) / 2;
    for (i = 0; i < 40; i++)
        b[i] = i >= x && i < x + n ? s[i - x] : ' ';
    b[40] = 0;
    jo_print(0, row, b);
}

static int make_square(jo_color color, int size)
{
    static jo_color pixels[NP_MAXP + 1][16 * 16];
    static int made;
    jo_img img;
    int i;
    for (i = 0; i < size * size; i++)
        pixels[made][i] = color;
    img.width = (unsigned short)size;
    img.height = (unsigned short)size;
    img.data = pixels[made++];
    return jo_sprite_add(&img);
}

#if EXAMPLE_AUTO
/* holds a random direction for a random time; different on each console */
static unsigned char auto_pad(void)
{
    static const unsigned char dirs[6] = {REC_UP, REC_DOWN, REC_LEFT, REC_RIGHT, REC_UP | REC_RIGHT, 0};
    static unsigned long seed;
    static int left;
    static unsigned char hold;
    if (!seed)
        seed = 0x2468ace1ul + (unsigned long)np_local * 0x9e3779b9ul;
    if (--left <= 0)
    {
        seed = seed * 1664525ul + 1013904223ul;
        left = 8 + (int)((seed >> 16) & 31);
        hold = dirs[(seed >> 24) % 6];
    }
    return hold;
}
#endif

static unsigned char local_pad(void)
{
    unsigned char r = 0;
#if EXAMPLE_AUTO
    r = auto_pad();
#else
    if (jo_is_pad1_key_pressed(JO_KEY_UP))
        r |= REC_UP;
    if (jo_is_pad1_key_pressed(JO_KEY_DOWN))
        r |= REC_DOWN;
    if (jo_is_pad1_key_pressed(JO_KEY_LEFT))
        r |= REC_LEFT;
    if (jo_is_pad1_key_pressed(JO_KEY_RIGHT))
        r |= REC_RIGHT;
#endif
    return r;
}

/* np_connect's waiting screen, about once a field. Nonzero cancels */
static int idle(int st)
{
    char b[48];
    if (st == NP_ST_MODEM)
        line(12, "STARTING THE LINK...");
    else if (st == NP_ST_DIAL)
        line(12, use_link == 1 ? "CALLING " EXAMPLE_NUMBER "..." : use_link == 2 ? "LOOKING FOR THE OTHER SATURN..."
                 : "CALLING THE PC BRIDGE...");
    else
    {
        line(12, "WAITING FOR ANOTHER PLAYER");
        sprintf(b, "IN THE HALL %d, GAMES PLAYING %d", np_hall[0], np_hall[2]);
        line(14, b);
        line(17, EXAMPLE_AUTO ? "" : "B: CANCEL");
    }
    return !EXAMPLE_AUTO && jo_is_pad1_key_pressed(JO_KEY_B);
}

static void show_message(const char *m)
{
    jo_clear_screen();
    message = m;
    wait_fields = 0;
    state = MESSAGE;
}

/* why np_connect found no game */
static const char *no_game(void)
{
    switch (np_fail)
    {
        case NP_FAIL_NETLINK:  return "NO NETLINK IN THE CARTRIDGE SLOT";
        case NP_FAIL_MODEM:    return "THE NETLINK DOES NOT ANSWER";
        case NP_FAIL_DIALTONE: return "NO PHONE LINE";
        case NP_FAIL_BUSY:     return "THE NUMBER IS BUSY";
        case NP_FAIL_ANSWER:   return use_link == 2 ? "NO OTHER SATURN ON THE CABLE" : "NOBODY ANSWERED THE CALL";
        case NP_FAIL_RELAY:    return use_link == 2 ? "THE OTHER SATURN PLAYS ANOTHER GAME" : "THE RELAY CLOSED THE LINE";
        case NP_FAIL_HALL:     return "NOBODY CAME TO PLAY";
        default:               return "THE LINE LOST BYTES";
    }
}

static void go_online(int which)
{
    static const nl_link *const links[5] = {0, &nl_netlink, &nl_taisen, &nl_usbcart, &nl_serial};
    unsigned char start[1];
    int p, r;
    use_link = which;
    nl_use = links[which];
    jo_clear_screen();
    r = np_connect(EXAMPLE_NUMBER, EXAMPLE_GAME_ID, 2, 2, idle);
    if (r <= 0)
    {
        show_message(r == 0 ? no_game() : "CANCELLED");
        return;
    }
    start[0] = (unsigned char)nl_fields;        /* player 0 chooses, every console gets its choice */
    if (!np_share(start, 1))
    {
        np_stop();
        show_message("THE OTHER PLAYER LEFT");
        return;
    }
    for (p = 0; p < NP_MAXP; p++)       /* every console starts from the same state */
    {
        square_x[p] = -60 + 40 * p;
        square_y[p] = (int)(start[0] % 101) - 50;
    }
    last_fields = nl_fields;
    jo_clear_screen();
    state = PLAYING;
}

/* FNV-1a over the whole game state */
static unsigned long state_sum(void)
{
    unsigned long h = 2166136261ul;
    int p;
    for (p = 0; p < np_players; p++)
    {
        h = (h ^ (unsigned long)square_x[p]) * 16777619ul;
        h = (h ^ (unsigned long)square_y[p]) * 16777619ul;
    }
    return h;
}

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void play(void)
{
    unsigned char rec[NP_REC_BYTES] = {0};
    unsigned long sum, now = nl_fields;
    char b[48];
    int p, k, fields, ax, ay;

    /* send this console's pad, get everyone's for this step */
    rec[0] = local_pad();
    fields = np_step(rec, (int)(now - last_fields));
    last_fields = now;
    if (!fields)
    {
        np_stop();
        show_message(np_end == NP_END_LEFT ? "THE OTHER PLAYER LEFT"
                     : np_end == NP_END_LINE ? "LINE LOST"
                     : np_end == NP_END_LOST ? "BYTES LOST ON THE LINE" : "NO NEWS FROM THE OTHER CONSOLE");
        return;
    }

    /* the game: every player's square, from the records only */
    for (p = 0; p < np_players; p++)
    {
        unsigned char r = np_rec(p)[0];
        int d = SPEED * fields;
        if (r & REC_UP)
            square_y[p] -= d;
        if (r & REC_DOWN)
            square_y[p] += d;
        if (r & REC_LEFT)
            square_x[p] -= d;
        if (r & REC_RIGHT)
            square_x[p] += d;
        square_x[p] = clamp(square_x[p], -150, 150);
        square_y[p] = clamp(square_y[p], -100, 100);
    }
    if (np_sums_due())
    {
        sum = state_sum();
        np_sums(&sum);
    }

    /* what is drawn may differ between consoles, the state may not. Your square is drawn where it will be: the pads
       this console already sent (np_ahead) will be played on every console, so moving it now guesses nothing */
    ax = square_x[np_local];
    ay = square_y[np_local];
    for (k = 1; k <= np_game_delay; k++)
    {
        unsigned char r = np_ahead(k)[0];
        int d = SPEED * fields;         /* the coming steps' length is not known yet: this one's */
        if (r & REC_UP)
            ay -= d;
        if (r & REC_DOWN)
            ay += d;
        if (r & REC_LEFT)
            ax -= d;
        if (r & REC_RIGHT)
            ax += d;
        ax = clamp(ax, -150, 150);
        ay = clamp(ay, -100, 100);
    }
    for (p = 0; p < np_players; p++)
        if (p != np_local)
            jo_sprite_draw3D(sprite_square[p], square_x[p], square_y[p], 500);
    jo_sprite_draw3D(sprite_square[np_local], ax, ay, 500);
    jo_sprite_draw3D(sprite_you, ax, ay, 400);
    sprintf(b, "PLAYER %d OF %d    STEP %d", np_local + 1, np_players, np_step_n);
    jo_print(1, 1, b);
    if (np_desync >= 0)
        sprintf(b, "OUT OF SYNC AT STEP %d      ", np_desync);
    else
        sprintf(b, "IN SYNC, %d CHECKS      ", np_sums_checked);
    jo_print(1, 2, b);
    sprintf(b, "%d BAUD, DELAY %d, %d BYTES LOST  ", nl_baud, np_game_delay, nl_lost);
    jo_print(1, 27, b);
}

static void frame(void)
{
    switch (state)
    {
        case TITLE:
            line(8, "SATURN-ONLINE: SQUARES");
            if (EXAMPLE_AUTO)
            {
                if (++wait_fields > 120)
                    go_online(EXAMPLE_LINK);
                break;
            }
            line(13, "START  ONLINE, BY THE NETLINK  ");
            line(15, "X      THE LINK CABLE          ");
            line(17, "Y      ONLINE, BY THE USB CART ");
            line(19, "Z      ONLINE, BY THE SERIAL   ");
            line(20, "       PORT AND A PC           ");
            if (jo_is_pad1_key_down(JO_KEY_START))
                go_online(1);
            else if (jo_is_pad1_key_down(JO_KEY_X))
                go_online(2);
            else if (jo_is_pad1_key_down(JO_KEY_Y))
                go_online(3);
            else if (jo_is_pad1_key_down(JO_KEY_Z))
                go_online(4);
            break;
        case PLAYING:
            play();
            break;
        case MESSAGE:
            line(12, message);
            if (++wait_fields > 180)
            {
                jo_clear_screen();
                wait_fields = 0;
                state = TITLE;
            }
            break;
    }
}

void jo_main(void)
{
    static const jo_color colors[NP_MAXP] = {JO_COLOR_Red, JO_COLOR_Blue, JO_COLOR_Green, JO_COLOR_Yellow};
    int p;
    jo_core_init(JO_COLOR_Black);
    jo_core_add_vblank_callback(nl_vblank);     /* the kit's clock */
    for (p = 0; p < NP_MAXP; p++)
        sprite_square[p] = make_square(colors[p], 16);
    sprite_you = make_square(JO_COLOR_White, 8);
    jo_core_add_callback(frame);
    jo_core_run();
}
