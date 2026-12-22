#ifndef PSTREE_APPS_H
#define PSTREE_APPS_H

#include <sys/types.h>

/* Whether pid is a running regular app (in the Dock); see apps.m */
int is_regular_app(pid_t pid);

#endif
