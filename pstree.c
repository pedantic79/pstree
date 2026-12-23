/*
 * pstree.c - display process tree
 *
 * Copyright (C) 1993-2002 Werner Almesberger
 * Copyright (C) 2002-2025 Craig Small <csmall@dropbear.xyz>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 * macOS port: process data comes from sysctl(3) and libproc instead of
 * /proc. Linux-only features (namespaces, security contexts, kernel
 * threads) are removed; the tree layout and output are unchanged.
 */


#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <getopt.h>
#include <pwd.h>
#include <errno.h>
#include <curses.h>
#include <term.h>
#include <termios.h>
#include <langinfo.h>
#include <assert.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <libproc.h>
#include <limits.h>
#include <locale.h>
#include <time.h>
#include <err.h>

#include "i18n.h"
#include "comm.h"
#include "apps.h"

/* Private flavor (xnu bsd/sys/proc_info_private.h): 64-bit thread IDs */
#ifndef PROC_PIDLISTTHREADIDS
#define PROC_PIDLISTTHREADIDS 28
#endif

#define DEFAULT_ROOT_PID 1

/* UTF-8 defines by Johan Myreen, updated by Ben Winslow */
#define UTF_V        "\342\224\202"        /* U+2502, Vertical line drawing char */
#define UTF_VR        "\342\224\234"        /* U+251C, Vertical and right */
#define UTF_H        "\342\224\200"        /* U+2500, Horizontal */
#define UTF_UR        "\342\224\224"        /* U+2514, Up and right */
#define UTF_HD        "\342\224\254"        /* U+252C, Horizontal and down */

#define VT_BEG        "\033(0\017"        /* use graphic chars */
#define VT_END        "\033(B"        /* back to normal char set */
#define VT_V        "x"                /* see UTF definitions above */
#define VT_VR        "t"
#define VT_H        "q"
#define VT_UR        "m"
#define        VT_HD        "w"

#define THREAD_FORMAT        "{%.*s}"        /* Format for thread names */

enum color_type {
    COLOR_NONE = 0,
    COLOR_AGE,
    NUM_COLOUR
};

typedef struct _proc {
    char comm[COMM_LEN + 2 + 1]; /* add another 2 for thread brackets */
    char **argv;                /* only used : argv[0] is 1st arg; undef if argc < 1 */
    int argc;                        /* with -a   : number of arguments, -1 if swapped    */
    pid_t pid;                  /* for threads: the owning process */
    uint64_t tid;               /* threads only: macOS thread ID */
    pid_t pgid;
    uid_t uid;
    char flags;
    double age;
    char *path;
    struct _child *children;
    struct _proc *parent;
    struct _proc *next;
} PROC;

/* For flags above */
#define PFLAG_HILIGHT   0x01
#define PFLAG_THREAD    0x02

typedef struct _child {
    PROC *child;
    struct _child *next;
} CHILD;

static struct {
    const char *empty_2;        /*    */
    const char *branch_2;        /* |- */
    const char *vert_2;                /* |  */
    const char *last_2;                /* `- */
    const char *single_3;        /* --- */
    const char *first_3;        /* -+- */
} sym_ascii = {
"  ", "|-", "| ", "`-", "---", "-+-"}

, sym_utf = {
"  ",
        UTF_VR UTF_H,
        UTF_V " ",
        UTF_UR UTF_H, UTF_H UTF_H UTF_H, UTF_H UTF_HD UTF_H}, sym_vt100 = {
"  ",
        VT_BEG VT_VR VT_H VT_END,
        VT_BEG VT_V VT_END " ",
        VT_BEG VT_UR VT_H VT_END,
        VT_BEG VT_H VT_H VT_H VT_END, VT_BEG VT_H VT_HD VT_H VT_END}

, *sym = &sym_ascii;

static PROC *list = NULL;

struct age_to_color {
    unsigned int age_seconds;
    char *color;
};

struct age_to_color age_to_color[] = {
    { 60, "\033[32m"},
    {3600,   "\033[33m"},
    {0,	    "\033[31m"}
    };

/* The buffers will be dynamically increased in size as needed. */
static int capacity = 0;
static int *width = NULL;
static int *more = NULL;

static int print_args = 0, compact = 1, user_change = 0, pids = 0, pgids = 0,
    show_parents = 0, by_pid = 0, trunc = 1, wait_end = 0,
    thread_names = 0, hide_threads = 0, show_paths = 0, hide_apple = 0;
static int output_width = 132;
static int cur_x = 1;
static char last_char = 0;
static int dumped = 0;                /* used by dump_by_user */
static int charlen = 0;                /* length of character */
static enum color_type color_highlight = COLOR_NONE;

static void fix_orphans(const pid_t root_pid);

/*
 * Determine the correct output width, what we use is:
 */
static int get_output_width(void)
{
    char *ep, *env_columns;
    struct winsize winsz;

    env_columns = getenv("COLUMNS");
    if (env_columns && *env_columns) {
        long t;
        t = strtol(env_columns, &ep, 0);
        if (!*ep && (t > 0) && (t < 0x7fffffffL))
            return (int)t;
    }
    if (ioctl(1, TIOCGWINSZ, &winsz) >= 0)
        if (winsz.ws_col)
            return winsz.ws_col;
    return 132;

}

/*
 * Allocates additional buffer space for width and more as needed.
 * The first call will allocate the first buffer.
 *
 * index  the index that will be used after the call
 *        to this function.
 */
static void ensure_buffer_capacity(int index)
{
    if (index >= capacity) {
        if (capacity == 0)
            capacity = 100;
        else
            capacity *= 2;
        if (!(width = realloc(width, capacity * sizeof(int)))) {
            perror("realloc");
            exit(1);
        }
        if (!(more = realloc(more, capacity * sizeof(int)))) {
            perror("realloc");
            exit(1);
        }
    }
}

/*
 * Frees any buffers allocated by ensure_buffer_capacity.
 */
static void free_buffers()
{
    if (width != NULL) {
        free(width);
        width = NULL;
    }
    if (more != NULL) {
        free(more);
        more = NULL;
    }
    capacity = 0;
}

static void free_children(CHILD *children)
{
    CHILD *walk, *next;

    walk = children;
    while (walk != NULL) {
        next = walk->next;
        free(walk);
        walk = next;
    }
}

static void free_proc()
{
    PROC *walk, *next;
    walk = list;
    while (walk != NULL) {
        next = walk->next;
        free_children(walk->children);
        if (walk->argv) {
            free(walk->argv[0]);
            free(walk->argv);
        }
        if (walk->path) {
            free(walk->path);
        }
        free(walk);
        walk = next;
    }
    list = NULL;
}

static void out_char(char c)
{
    if (charlen == 0) {                /* "new" character */
        if ((c & 0x80) == 0) {
            charlen = 1;        /* ASCII */
        } else if ((c & 0xe0) == 0xc0) {        /* 110.. 2 bytes */
            charlen = 2;
        } else if ((c & 0xf0) == 0xe0) {        /* 1110.. 3 bytes */
            charlen = 3;
        } else if ((c & 0xf8) == 0xf0) {        /* 11110.. 4 bytes */
            charlen = 4;
        } else {
            charlen = 1;
        }
        cur_x++;                /* count first byte of whatever it is only */
    }
    charlen--;
    if (!trunc || cur_x <= output_width)
        putchar(c);
    else {
        if (trunc && (cur_x == output_width + 1))
            putchar('+');
    }
}


static void out_string(const char *str)
{
    while (*str)
        out_char(*str++);
}


static int out_int(int x)
{                                /* non-negative integers only */
    int digits, div;

    digits = 0;
    for (div = 1; x / div; div *= 10)
        digits++;
    if (!digits)
        digits = 1;
    for (div /= 10; div; div /= 10)
        out_char('0' + (x / div) % 10);
    return digits;
}

/* macOS thread IDs are 64-bit, so they don't fit out_int() */
static void out_tid(uint64_t tid)
{
    char buf[21];

    snprintf(buf, sizeof buf, "%llu", (unsigned long long) tid);
    out_string(buf);
}

static void out_newline(void)
{
    if (last_char && cur_x == output_width)
        putchar(last_char);
    last_char = 0;
    putchar('\n');
    cur_x = 1;
}

static void reset_color(void)
{
    if (color_highlight != COLOR_NONE) {
        char *str = "\033[0m";
        while (*str) putchar(*str++);
    }
}

static void print_proc_color(const int process_age)
{
    struct age_to_color *p;
    switch(color_highlight) {
    case COLOR_AGE:
        for(p=age_to_color; p->age_seconds != 0; p++)
        if (process_age < p->age_seconds) break;

        char *str = p->color;
        while (*str) putchar(*str++);
        break;
    default:
        break;
    }
}

/*
 * Threads are skipped: on macOS thread IDs and PIDs are separate number
 * spaces, and a thread's pid field holds its owning process.
 */
static PROC *find_proc(pid_t pid)
{
    PROC *walk;

    for (walk = list; walk; walk = walk->next) {
        if (walk->pid == pid && !(walk->flags & PFLAG_THREAD))
            return walk;
    }
    return NULL;
}

/* Key for -n: threads sort by thread ID, processes by PID */
static uint64_t sort_id(const PROC *p)
{
    return (p->flags & PFLAG_THREAD) ? p->tid : (uint64_t) p->pid;
}

static PROC *new_proc(const char *comm, pid_t pid, uid_t uid)
{
    PROC *new;

    if (!(new = malloc(sizeof(PROC)))) {
        perror("malloc");
        exit(1);
    }

    strncpy(new->comm, comm, COMM_LEN+2);
    new->comm[COMM_LEN+1] = '\0';     /* make sure nul terminated*/
    new->pid = pid;
    new->tid = 0;
    new->uid = uid;
    new->flags = 0;
    new->argc = 0;
    new->argv = NULL;
    new->path = NULL;
    new->children = NULL;
    new->parent = NULL;
    new->next = list;
    return list = new;
}


static void add_child(PROC * parent, PROC * child)
{
    CHILD *new, **walk;
    int cmp;

    if (!(new = malloc(sizeof(CHILD)))) {
        perror("malloc");
        exit(1);
    }
    new->child = child;
    for (walk = &parent->children; *walk; walk = &(*walk)->next)
        if (by_pid) {
            if (sort_id((*walk)->child) > sort_id(child))
                break;
        } else if ((cmp = strcmp((*walk)->child->comm, child->comm)) > 0) {
            break; }
        else if (!cmp && (*walk)->child->uid > child->uid)
            break;
    new->next = *walk;
    *walk = new;
}


static void set_args(PROC * this, const char *args, int size)
{
    char *start;
    int i;

    if (!size) {
        this->argc = -1;
        return;
    }
    this->argc = 0;
    for (i = 0; i < size - 1; i++)
        if (!args[i]) {
            this->argc++;
            /* now skip consecutive NUL */
            while(!args[i] && (i < size -1 ))
                i++;
        }
    if (!this->argc)
        return;
    if (!(this->argv = malloc(sizeof(char *) * this->argc))) {
        perror("malloc");
        exit(1);
    }
    start = strchr(args, 0) + 1;
    size -= start - args;
    if (!(this->argv[0] = malloc((size_t) size))) {
        perror("malloc");
        exit(1);
    }
    start = memcpy(this->argv[0], start, (size_t) size);
    for (i = 1; i < this->argc; i++)
        this->argv[i] = start = strchr(start, 0) + 1;
}

static void set_path(PROC *this, const char *path, int size)
{
    if (!(this->path = malloc(size))) {
        perror("malloc");
        exit(1);
    }
    memcpy(this->path, path, (size_t) size);
}

static void
rename_proc(PROC *this, const char *comm, uid_t uid)
{
    PROC *tmp_child, *parent;
    CHILD **walk;

    strncpy(this->comm, comm, COMM_LEN+2);
    this->comm[COMM_LEN+1] = '\0';
    this->uid = uid;

    /* Re-sort children in parent, now we have a name */
    if (!by_pid && this->parent) {
        parent = this->parent;
        for (walk = &parent->children; *walk; walk = &(*walk)->next) {
            if (
                ((*walk)->next != NULL) &&
                strcmp((*walk)->child->comm, (*walk)->next->child->comm) > 0 ) {
                tmp_child = (*walk)->child;
                (*walk)->child = (*walk)->next->child;
                (*walk)->next->child = tmp_child;
            }
        }
    }
}

static PROC *
add_proc(const char *comm, pid_t pid, pid_t ppid, pid_t pgid, uid_t uid,
         const char *args, int args_size, char isthread, double process_age_sec,
         const char *path, int path_size)
{
    PROC *this, *parent;

    if (!(this = find_proc(pid)))
        this = new_proc(comm, pid, uid);
    else {
        rename_proc(this, comm, uid);
    }
    if (args)
        set_args(this, args, args_size);
    if (path)
        set_path(this, path, path_size);        
    if (pid == ppid)
        ppid = 0;
    this->pgid = pgid;
    this->age = process_age_sec;
    if (isthread)
      this->flags |= PFLAG_THREAD;
    if (!(parent = find_proc(ppid))) {
        parent = new_proc("?", ppid, 0);
    }
    if (pid != 0) {
      add_child(parent, this);
      this->parent = parent;
    }
    return this;
}

/*
 * Threads get their own entry rather than going through add_proc(),
 * because a thread ID can equal an unrelated PID on macOS.
 */
static void
add_thread(PROC *process, const char *threadname, uint64_t tid)
{
    PROC *this;

    this = new_proc(threadname, process->pid, process->uid);
    this->tid = tid;
    this->pgid = process->pgid;
    this->age = process->age;
    this->flags |= PFLAG_THREAD;

    add_child(process, this);
    this->parent = process;
}


static int tree_equal(const PROC * a, const PROC * b)
{
    const CHILD *walk_a, *walk_b;

    if (strcmp(a->comm, b->comm))
        return 0;
    if (user_change && a->uid != b->uid)
        return 0;
    for (walk_a = a->children, walk_b = b->children; walk_a && walk_b;
         walk_a = walk_a->next, walk_b = walk_b->next)
        if (!tree_equal(walk_a->child, walk_b->child))
            return 0;
    return !(walk_a || walk_b);
}

static int
out_args(char *mystr)
{
  char *here;
  int strcount=0;
  char tmpstr[5];

  for (here = mystr; *here; here++) {
    if (*here == '\\') {
      out_string("\\\\");
      strcount += 2;
    } else if (*here >= ' ' && *here <= '~') {
      out_char(*here);
      strcount++;
    } else {
      sprintf(tmpstr, "\\%03o", (unsigned char) *here);
      out_string(tmpstr);
      strcount += 4;
    }
  } /* for */
  return strcount;
}

static void
dump_tree(PROC * current, int level, int rep, int leaf, int last,
          uid_t prev_uid, int closing)
{
    CHILD *walk, *next, *tmp_child, **scan;
    const struct passwd *pw;
    int lvl, i, add, offset, len, swapped, info, count, comm_len, first;
    const char *tmp, *here;

    assert(closing >= 0);
    if (!current)
        return;
    if (!leaf)
        for (lvl = 0; lvl < level; lvl++) {
            for (i = width[lvl] + 1; i; i--)
                out_char(' ');
            out_string(lvl ==
                       level -
                       1 ? last ? sym->last_2 : sym->branch_2 : more[lvl +
                                                                     1] ?
                       sym->vert_2 : sym->empty_2);
        }

    if (rep < 2)
        add = 0;
    else {
        add = out_int(rep) + 2;
        out_string("*[");
    }
    print_proc_color(current->age);
    if ((current->flags & PFLAG_HILIGHT) && (tmp = tgetstr("md", NULL)))
        tputs(tmp, 1, putchar);
    swapped = info = print_args;
    if (swapped && current->argc < 0)
        out_char('(');
    comm_len = out_args(current->comm);
    offset = cur_x;
    if (pids) {
        out_char(info++ ? ',' : '(');
        if (current->flags & PFLAG_THREAD)
            out_tid(current->tid);
        else
            (void) out_int(current->pid);
    }
    if (pgids) {
        out_char(info++ ? ',' : '(');
        (void) out_int(current->pgid);
    }
    if (user_change && prev_uid != current->uid) {
        out_char(info++ ? ',' : '(');
        if ((pw = getpwuid(current->uid)))
            out_string(pw->pw_name);
        else
            (void) out_int(current->uid);
    }
    if (show_paths && current->path) {
        out_char(info++ ? ',' : '(');
        out_string(current->path);
    }
    if ((swapped && print_args && current->argc < 0) || (!swapped && info))
        out_char(')');
    if ((current->flags & PFLAG_HILIGHT) && (tmp = tgetstr("me", NULL)))
        tputs(tmp, 1, putchar);
    if (print_args) {
        for (i = 0; i < current->argc; i++) {
            if (i < current->argc - 1)        /* Space between words but not at the end of last */
                out_char(' ');
            len = 0;
            for (here = current->argv[i]; *here; here++)
                len += *here >= ' ' && *here <= '~' ? 1 : 4;
            if (cur_x + len <=
                output_width - (i == current->argc - 1 ? 0 : 4) || !trunc)
              out_args(current->argv[i]);
            else {
                out_string("...");
                break;
            }
        }
    }
    reset_color();
    if (print_args || !current->children)
    {
        while (closing--)
            out_char(']');
        out_newline();
    }
    ensure_buffer_capacity(level);
    more[level] = !last;

    if (print_args)
    {
        width[level] = swapped + (comm_len > 1 ? 0 : -1);
        count=0;
        first=1;
        for (walk = current->children; walk; walk = next) {
          next = walk->next;
          count=0;
          if (compact && (walk->child->flags & PFLAG_THREAD)) {
            scan = &walk->next;
            while (*scan) {
              if (!tree_equal(walk->child, (*scan)->child)) {
                scan = &(*scan)->next;
              } else {
                if (next == *scan)
                  next = (*scan)->next;
                count++;
                tmp_child = (*scan)->next;
                free(*scan);
                *scan = tmp_child;
              }
            }
            dump_tree(walk->child, level + 1, count + 1,
                  0, !next, current->uid, closing+ (count ? 2 : 1));
                 //closing + (count ? 1 : 0));
          } else {
          dump_tree(walk->child, level + 1, 1, 0, !walk->next,
                      current->uid, 0);
          }
        }
        return;
    }
    width[level] = comm_len + cur_x - offset + add;
    if (cur_x >= output_width && trunc) {
        out_string(sym->first_3);
        out_string("+");
        out_newline();
        return;
    }
    first = 1;
    for (walk = current->children; walk; walk = next) {
        count = 0;
        next = walk->next;
        if (compact) {
            scan = &walk->next;
            while (*scan)
                if (!tree_equal(walk->child, (*scan)->child))
                    scan = &(*scan)->next;
                else {
                    if (next == *scan)
                        next = (*scan)->next;
                    count++;
                    tmp_child = (*scan)->next;
                    free(*scan);
                    *scan = tmp_child;
                }
        }
        if (first) {
            out_string(next ? sym->first_3 : sym->single_3);
            first = 0;
        }
        dump_tree(walk->child, level + 1, count + 1,
                  walk == current->children, !next, current->uid,
                  closing + (count ? 1 : 0));
    }
}


static void dump_by_user(PROC * current, uid_t uid)
{
    const CHILD *walk;

    if (!current)
        return;

    if (current->uid == uid) {
        if (dumped)
            putchar('\n');
        dump_tree(current, 0, 1, 1, 1, uid, 0);
        dumped = 1;
        return;
    }
    for (walk = current->children; walk; walk = walk->next)
        dump_by_user(walk->child, uid);
}

static void trim_tree_by_parent(PROC * current)
{
  if (!current)
    return;

  PROC * parent = current->parent;

  if (!parent)
    return;

  free_children(parent->children);
  parent->children = NULL;
  add_child(parent, current);
  trim_tree_by_parent(parent);
}


/* Seconds since the process started, from its kinfo_proc start time */
static double process_age(const struct timeval *start)
{
    struct timeval now;
    double age;

    if (gettimeofday(&now, NULL) != 0) {
        perror("gettimeofday():");
        exit(EXIT_FAILURE);
    }

    age = (now.tv_sec - start->tv_sec) + (now.tv_usec - start->tv_usec) * 1.0e-6;
    if (age < 0)
        return 0;
    return age;
}

static char* get_threadname(const pid_t pid, const uint64_t tid, const char *comm)
{
    struct proc_threadinfo ti;
    char *threadname;

    if (! (threadname = malloc(COMM_LEN + 2 + 1))) {
        exit(2);
    }

    if (thread_names
            && proc_pidinfo(pid, PROC_PIDTHREADID64INFO, tid, &ti, sizeof ti) == sizeof ti
            && ti.pth_name[0] != '\0') {
        sprintf(threadname, THREAD_FORMAT, COMM_LEN, ti.pth_name);
        return threadname;
    }

    /* Unnamed threads, like on Linux, show the process name */
    sprintf(threadname, THREAD_FORMAT, COMM_LEN, comm);
    return threadname;
}

static int compare_pid(const void *a, const void *b)
{
    pid_t pa = ((const struct kinfo_proc *) a)->kp_proc.p_pid;
    pid_t pb = ((const struct kinfo_proc *) b)->kp_proc.p_pid;

    return (pa > pb) - (pa < pb);
}

/*
 * Snapshot of every process, from sysctl(KERN_PROC_ALL), sorted by PID:
 * siblings with the same name keep the order they are added in, and on
 * Linux that is /proc's PID order.
 */
static struct kinfo_proc *get_proc_table(size_t *count)
{
    int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL };
    struct kinfo_proc *procs = NULL;
    size_t size;
    int tries;

    for (tries = 0; tries < 10; tries++) {
        if (sysctl(mib, 3, NULL, &size, NULL, 0) < 0)
            err(EXIT_FAILURE, "sysctl(KERN_PROC_ALL)");

        size += size / 8;        /* room for processes started meanwhile */
        if (!(procs = realloc(procs, size))) {
            perror("realloc");
            exit(1);
        }

        if (sysctl(mib, 3, procs, &size, NULL, 0) == 0) {
            *count = size / sizeof(*procs);
            qsort(procs, *count, sizeof(*procs), compare_pid);
            return procs;
        }
        if (errno != ENOMEM)
            err(EXIT_FAILURE, "sysctl(KERN_PROC_ALL)");
    }
    errx(EXIT_FAILURE, "sysctl(KERN_PROC_ALL): process table keeps growing");
}

/*
 * proc_name() gives a name of up to 2*MAXCOMLEN-1 characters, but only
 * for our own processes (or as root); otherwise p_comm is all we get, cut
 * at MAXCOMLEN. When the name may have been cut and it is a prefix of the
 * executable's name, use the executable's name instead.
 */
static void get_comm(const struct kinfo_proc *kp, char *comm, size_t size)
{
    char path[PROC_PIDPATHINFO_MAXSIZE];
    const char *base;
    pid_t pid = kp->kp_proc.p_pid;

    if (proc_name(pid, comm, size) <= 0)
        strlcpy(comm, kp->kp_proc.p_comm, size);
    if (strlen(comm) < MAXCOMLEN)
        return;

    if (proc_pidpath(pid, path, sizeof path) <= 0)
        return;
    base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!strncmp(base, comm, strlen(comm)))
        strlcpy(comm, base, size);
}

/*
 * Copy a process's arguments into buffer in the /proc/PID/cmdline layout
 * ("argv0\0argv1\0...\0"), at most buffer_size bytes, like read(2) would.
 * KERN_PROCARGS2 holds argc, the exec path and padding, then argv, then
 * the environment. Returns the byte count, or -1 if the arguments can't
 * be read: another user's process when not root, or one that is gone.
 */
static int read_cmdline(pid_t pid, char *buffer, size_t buffer_size)
{
    static char *procargs = NULL;
    static size_t argmax = 0;
    int mib[3] = { CTL_KERN, KERN_PROCARGS2, pid };
    char *p, *end, *start;
    size_t size, len;
    int argc, i;

    if (!procargs) {
        int argmax_mib[2] = { CTL_KERN, KERN_ARGMAX };
        int value;

        size = sizeof value;
        if (sysctl(argmax_mib, 2, &value, &size, NULL, 0) < 0)
            err(EXIT_FAILURE, "sysctl(KERN_ARGMAX)");
        argmax = (size_t) value;
        if (!(procargs = malloc(argmax))) {
            perror("malloc");
            exit(1);
        }
    }

    size = argmax;
    if (sysctl(mib, 3, procargs, &size, NULL, 0) < 0 || size < sizeof argc)
        return -1;

    memcpy(&argc, procargs, sizeof argc);
    end = procargs + size;
    p = procargs + sizeof argc;

    p += strnlen(p, end - p);        /* exec path */
    while (p < end && *p == '\0')    /* padding */
        p++;

    start = p;
    for (i = 0; i < argc && p < end; i++)
        p += strnlen(p, end - p) + 1;
    if (p > end)
        p = end;

    len = p - start;
    if (len > buffer_size)
        len = buffer_size;
    memcpy(buffer, start, len);
    return (int) len;
}

/*
 * --hide-apple: Apple's processes are those whose executable is in a
 * SIP-protected directory that only macOS writes to. /bin and /usr/bin
 * are left out: they hold the shells and tools people run themselves.
 * /System/ also covers the cryptexes in /System/Volumes/Preboot. Apps
 * people open (regular apps, see apps.m) are theirs, even Safari or
 * Finder. /System/Volumes/Data/ is the writable Data volume, so paths
 * there are not Apple's. A process whose path can't be read is not
 * Apple's, except kernel_task (PID 0), which has no executable.
 */
static int is_apple(pid_t pid)
{
    static const char *const prefixes[] = {
        "/System/", "/Library/Apple/", "/usr/libexec/", "/usr/sbin/", "/sbin/"
    };
    static const char data[] = "/System/Volumes/Data/";
    char path[PROC_PIDPATHINFO_MAXSIZE];
    size_t i;

    if (pid == 0)
        return 1;
    if (proc_pidpath(pid, path, sizeof path) <= 0)
        return 0;
    if (!strncmp(path, data, strlen(data)))
        return 0;

    for (i = 0; i < sizeof prefixes / sizeof *prefixes; i++)
        if (!strncmp(path, prefixes[i], strlen(prefixes[i])))
            return !is_regular_app(pid);
    return 0;
}

/*
 * --hide-apple: unlink the subtrees that hold only Apple's processes.
 * An Apple process stays when something below it stays, which keeps the
 * path from launchd to the user's processes, and when something above it
 * is not Apple's, which keeps the tools the user runs (ping, lsof).
 * The process given to -H stays, though its Apple-only subtrees don't.
 * Threads go with their process. Unlinked processes stay in the list,
 * already pruned, so "pstree PID" and -s still find them.
 * Returns whether current stays.
 *
 * Processes are classified here, after read_proc(): asking AppKit for the
 * regular apps starts a thread in pstree, which read_proc() would list.
 */
static int prune_apple(PROC *current, int below_other, pid_t keep_pid)
{
    CHILD **walk, *gone;
    int keep;

    below_other = below_other || !is_apple(current->pid);
    keep = below_other || (keep_pid && current->pid == keep_pid);

    for (walk = &current->children; *walk; ) {
        if ((*walk)->child->flags & PFLAG_THREAD) {
            walk = &(*walk)->next;
        } else if (prune_apple((*walk)->child, below_other, keep_pid)) {
            keep = 1;
            walk = &(*walk)->next;
        } else {
            gone = *walk;
            *walk = gone->next;
            free(gone);
        }
    }
    return keep;
}

static void hide_apple_procs(pid_t keep_pid)
{
    PROC *walk;

    for (walk = list; walk; walk = walk->next)
        if (!walk->parent)
            (void) prune_apple(walk, 0, keep_pid);
}

/*
 * Add a process's threads as {name} children. Listing them is only
 * allowed for our own processes (or as root), so others show none.
 */
static void add_threads(PROC *process, const char *comm)
{
    static uint64_t *tids = NULL;
    static size_t tids_capacity = 0;
    int bytes, n, i;

    if (!tids_capacity) {
        tids_capacity = 256;
        if (!(tids = malloc(tids_capacity * sizeof(*tids)))) {
            perror("malloc");
            exit(1);
        }
    }

    for (;;) {
        bytes = proc_pidinfo(process->pid, PROC_PIDLISTTHREADIDS, 0, tids,
                             (int) (tids_capacity * sizeof(*tids)));
        if (bytes <= 0)
            return;
        if ((size_t) bytes < tids_capacity * sizeof(*tids))
            break;

        tids_capacity *= 2;
        if (!(tids = realloc(tids, tids_capacity * sizeof(*tids)))) {
            perror("realloc");
            exit(1);
        }
    }

    /* tids[0] is the main thread, which is the process itself */
    n = bytes / (int) sizeof(*tids);
    for (i = 1; i < n; i++) {
        char *threadname;

        threadname = get_threadname(process->pid, tids[i], comm);
        add_thread(process, threadname, tids[i]);
        free(threadname);
    }
}

/*
 * Build the process list from a sysctl(KERN_PROC_ALL) snapshot. The
 * argument and path buffers are cut at the output width, as upstream.
 */
static void read_proc(const pid_t root_pid)
{
  struct kinfo_proc *procs;
  size_t count, n;
  char comm[COMM_LEN + 1];
  char path[PROC_PIDPATHINFO_MAXSIZE];
  char *buffer, *buffer2, *args;
  size_t buffer_size;
  pid_t pid, ppid, pgid;
  uid_t uid;
  int size, lnksize;
  double process_age_sec;
  PROC *this;

  if (trunc)
    buffer_size = output_width + 1;
  else
    buffer_size = BUFSIZ + 1;

  if (!print_args) {
    buffer = NULL;
    size = 0;
  }
  else if (!(buffer = malloc(buffer_size))) {
    perror("malloc");
    exit(1);
  }
  if (!show_paths) {
    buffer2 = NULL;
    lnksize = 0;
  }
  else if (!(buffer2 = malloc(buffer_size))) {
    perror("malloc");
    exit(1);
  }

  procs = get_proc_table(&count);
  if (count == 0) {
    fprintf(stderr, _("No processes found.\n"));
    exit(1);
  }

  for (n = 0; n < count; n++) {
    const struct kinfo_proc *kp = &procs[n];

    pid = kp->kp_proc.p_pid;
    ppid = kp->kp_eproc.e_ppid;
    pgid = kp->kp_eproc.e_pgid;
    uid = kp->kp_eproc.e_ucred.cr_uid;
    process_age_sec = process_age(&kp->kp_proc.p_starttime);
    get_comm(kp, comm, sizeof comm);

    /* Unreadable arguments show just the name, not "(name)", which
     * psmisc keeps for processes whose argument list is empty. */
    args = NULL;
    size = 0;
    if (print_args && (size = read_cmdline(pid, buffer, buffer_size)) >= 0) {
      /* If we have read the maximum screen length of args,
       * bring it back by one to stop overflow */
      if (size >= (int)buffer_size)
        size--;
      if (size)
        buffer[size++] = 0;
      args = buffer;
    } else {
      size = 0;
    }

    lnksize = 0;
    if (show_paths && (lnksize = proc_pidpath(pid, path, sizeof path)) > 0) {
      /* As above. */
      if (lnksize >= (int)buffer_size)
        lnksize = (int)buffer_size - 1;
      memcpy(buffer2, path, (size_t) lnksize);
      buffer2[lnksize++] = 0;
    } else {
      lnksize = 0;
    }

    this = add_proc(comm, pid, ppid, pgid, uid, args, size, 0,
                    process_age_sec, lnksize ? buffer2 : NULL, lnksize);
    if (!hide_threads)
      add_threads(this, comm);
  }

  free(procs);
  fix_orphans(root_pid);
  if (print_args)
    free(buffer);
  if (show_paths)
    free(buffer2);
}


/* When using kernel 3.3 with hidepid feature enabled on /proc
 * then we need fake root pid and gather all the orphan processes
 * that is, processes with no known parent
 * As we cannot be sure if it is just the root pid or others missing
 * we gather the lot
 */
static void fix_orphans(const pid_t root_pid)
{
    PROC *root, *walk;

    if (!(root = find_proc(root_pid))) {
        root = new_proc("?", root_pid, 0);
    }
    for (walk = list; walk; walk = walk->next) {
        if (walk->pid == 1 || walk->pid == 0)
            continue;
        if (walk->parent == NULL) {
            add_child(root, walk);
            walk->parent = root;
        }
    }
}


static void usage(void)
{
    fprintf(stderr, _(
             "Usage: pstree [-acglpPstTuxX] [ -h | -H PID ] [ -n ]\n"
             "              [ -A | -G | -U ] [ PID | USER ]\n"
             "   or: pstree -V\n"));
    fprintf(stderr, _(
             "\n"
             "Display a tree of processes.\n\n"));
    fprintf(stderr, _(
             "  -a, --arguments     show command line arguments\n"
             "  -A, --ascii         use ASCII line drawing characters\n"
             "  -c, --compact-not   don't compact identical subtrees\n"));
    fprintf(stderr, _(
	     "  -C, --color=TYPE    color process by attribute\n"
	     "                      (age)\n"));
    fprintf(stderr, _(
             "  -g, --show-pgids    show process group ids; implies -c\n"
             "  -G, --vt100         use VT100 line drawing characters\n"));
    fprintf(stderr, _(
             "  -h, --highlight-all highlight current process and its ancestors\n"
             "  -H PID, --highlight-pid=PID\n"
             "                      highlight this process and its ancestors\n"
             "  -l, --long          don't truncate long lines\n"));
    fprintf(stderr, _(
             "  -n, --numeric-sort  sort output by PID\n"
             "  -p, --show-pids     show PIDs; implies -c\n"));
    fprintf(stderr, _(
             "  -s, --show-parents  show parents of the selected process\n"
             "  -t, --thread-names  show full thread names\n"
             "  -T, --hide-threads  hide threads, show only processes\n"));
    fprintf(stderr, _(
             "  -u, --uid-changes   show uid transitions\n"
             "  -U, --unicode       use UTF-8 (Unicode) line drawing characters\n"
             "  -V, --version       display version information\n"));
    fprintf(stderr, _(
             "  -P, --show-paths    show full path to the selected process\n"));
    fprintf(stderr, _(
             "  -x, --hide-apple    hide subtrees made of only Apple's processes\n"
             "  -X, --show-apple    show Apple's processes; cancels an earlier -x\n"));
    fprintf(stderr, _("\n"
              "  PID    start at this PID; default is 1 (launchd)\n"
              "  USER   show only trees rooted at processes of this user\n\n"));
    exit(1);
}

void print_version()
{
    fprintf(stderr, _("pstree (PSmisc) %s, macOS port\n"), VERSION);
    fprintf(stderr,
            _
            ("Copyright (C) 1993-2024 Werner Almesberger and Craig Small\n\n"));
    fprintf(stderr,
            _("PSmisc comes with ABSOLUTELY NO WARRANTY.\n"
              "This is free software, and you are welcome to redistribute it under\n"
              "the terms of the GNU General Public License.\n"
              "For more information about these matters, see the files named COPYING.\n"));
}


int main(int argc, char **argv)
{
    PROC *current;
    const struct passwd *pw;
    pid_t pid, highlight, root_pid;
    char termcap_area[1024];
    char *termname, *endptr;
    int c, pid_set = 0;

    struct option options[] = {
        {"arguments", 0, NULL, 'a'},
        {"ascii", 0, NULL, 'A'},
        {"compact-not", 0, NULL, 'c'},
        {"color", 1, NULL, 'C'},
        {"vt100", 0, NULL, 'G'},
        {"highlight-all", 0, NULL, 'h'},
        {"highlight-pid", 1, NULL, 'H'},
        {"long", 0, NULL, 'l'},
        {"numeric-sort", 0, NULL, 'n'},
        {"show-pids", 0, NULL, 'p'},
        {"show-pgids", 0, NULL, 'g'},
        {"show-parents", 0, NULL, 's'},
        {"thread-names", 0, NULL, 't'},
        {"hide-threads", 0, NULL, 'T'},
        {"uid-changes", 0, NULL, 'u'},
        {"unicode", 0, NULL, 'U'},
        {"version", 0, NULL, 'V'},
        {"show-paths", 0, NULL, 'P'},
        {"hide-apple", 0, NULL, 'x'},
        {"show-apple", 0, NULL, 'X'},
        { 0, 0, 0, 0 }
    };

    output_width = get_output_width();
    root_pid = DEFAULT_ROOT_PID;
    pid = root_pid;
    highlight = 0;
    pw = NULL;

    setlocale(LC_ALL, "");
#ifdef ENABLE_NLS
    bindtextdomain(PACKAGE, LOCALEDIR);
    textdomain(PACKAGE);
#endif

    if (!strcmp(getprogname(), "pstree.x11"))
        wait_end = 1;

    /*
     * Attempt to figure out a good default symbol set.  Will be overriden by
     * command-line options, if given.
     */

    if (isatty(1) && !strcmp(nl_langinfo(CODESET), "UTF-8")) {
        /* Use UTF-8 symbols if the locale's character set is UTF-8. */
        sym = &sym_utf;
    } else if (isatty(1) && (termname = getenv("TERM")) &&
               (strlen(termname) > 0) &&
               (setupterm(NULL, 1 /* stdout */ , NULL) == OK) &&
               (tigetstr("acsc") != NULL) && (tigetstr("acsc") != (char *)-1)) {
        /*
         * Failing that, if TERM is defined, a non-null value, and the terminal
         * has the VT100 graphics charset, use it.
         */
        /* problems with VT100 on some terminals, making this ascci
         * for now
         */
        sym = &sym_ascii;
    } else {
        /* Otherwise, fall back to ASCII. */
        sym = &sym_ascii;
    }

    while ((c =
            getopt_long(argc, argv, "aAcC:GhH:npglstTuUVPxX", options,
                        NULL)) != -1)
        switch (c) {
        case 'a':
            print_args = 1;
            break;
        case 'A':
            sym = &sym_ascii;
            break;
        case 'c':
            compact = 0;
            break;
        case 'C':
	    if (strcasecmp("age", optarg) == 0) {
		color_highlight = COLOR_AGE;
	    } else {
		usage();
	    }
            break;
        case 'G':
            sym = &sym_vt100;
            break;
        case 'h':
            if (highlight)
                usage();
            if (getenv("TERM")
                && tgetent(termcap_area, getenv("TERM")) > 0)
                highlight = getpid();
            break;
        case 'H':
            if (highlight)
                usage();
            if (!getenv("TERM")) {
                fprintf(stderr, _("TERM is not set\n"));
                return 1;
            }
            if (tgetent(termcap_area, getenv("TERM")) <= 0) {
                fprintf(stderr, _("Can't get terminal capabilities\n"));
                return 1;
            }
            if (!(highlight = atoi(optarg)))
                usage();
            break;
        case 'l':
            trunc = 0;
            break;
        case 'n':
            by_pid = 1;
            break;
        case 'p':
            pids = 1;
            compact = 0;
            break;
        case 'g':
            pgids = 1;
            break;
        case 's':
            show_parents = 1;
            break;
        case 't':
            thread_names = 1;
            break;
        case 'T':
            hide_threads = 1;
            break;
        case 'u':
            user_change = 1;
            break;
        case 'U':
            sym = &sym_utf;
            break;
        case 'V':
            print_version();
            return 0;
        case 'P':
            show_paths = 1;
            break;
        case 'x':
            hide_apple = 1;
            break;
        case 'X':
            hide_apple = 0;
            break;
        default:
            usage();
        }
    if (optind == argc - 1) {
        if (isdigit(*argv[optind])) {
            pid = (pid_t) strtol(argv[optind++], &endptr, 10);
            pid_set = 1;
            if (endptr[0] != '\0')
                usage();
        } else if (!(pw = getpwnam(argv[optind++]))) {
            fprintf(stderr, _("No such user name: %s\n"),
                    argv[optind - 1]);
            return 1;
        }
    }
    if (optind != argc)
        usage();
    read_proc(root_pid);
    if (hide_apple)
        hide_apple_procs(highlight);
    for (current = find_proc(highlight); current;
         current = current->parent)
        current->flags |= PFLAG_HILIGHT;

    if(show_parents && pid_set == 1) {
      PROC *child_proc;

      if ( (child_proc = find_proc(pid)) == NULL) {
	      fprintf(stderr, _("Process %d not found.\n"), pid);
	      return 1;
      }
      trim_tree_by_parent(child_proc);

      pid = root_pid;
    }

    if (!pw) {
        dump_tree(find_proc(pid), 0, 1, 1, 1, 0, 0);
    } else {
        dump_by_user(find_proc(root_pid), pw->pw_uid);
        if (!dumped) {
            fprintf(stderr, _("No processes found.\n"));
            return 1;
        }
    }
    free_buffers();
    free_proc();
    if (wait_end == 1) {
        fprintf(stderr, _("Press return to close\n"));
        (void) getchar();
    }

    return 0;
}
