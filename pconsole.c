/*
    pconsole WJ101
    Copyright (C) 2001  Walter de Jong <walter@heiho.net>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/
/*
	pconsole.c	WJ101
*/

#include "config.h"
#include "pconsole.h"
#include "commands.h"
#include "cstring.h"
#include "terminal.h"
#include "Conn.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>

#if defined(HAVE_PRIV_H) && defined(HAVE_GETPPRIV) && defined(HAVE_SETPPRIV)
#include <priv.h>
#ifdef PRIV_SYS_ADMIN
#define HAVE_SOLARIS_PRIVS 1
#endif
#endif

#ifdef HAVE_SYS_IOCTL_H
#include <sys/ioctl.h>
#endif

#include <sys/termios.h>

#ifndef TIOCSTI
#define TIOCSTI	0x5412
#endif

#define KEY_CTRL(x)		((x) - 'A' + 1)

int flags = FLAGS_ECHO;

void command_mode(void) {
char buf[256], *p;

	terminal_mode(TERMINAL_COOKED);
	printf("\n"
		"pconsole command mode\n"
		">>> ");
	fflush(stdout);

	flags |= FLAGS_CMD_MODE;
	while((p = fgets(buf, 256, stdin)) != NULL) {
		cstrip_line(buf);
		if (*buf)
			pcommand(buf);

		if (flags & FLAGS_CMD_MODE) {
			if (*buf)
				printf("\n");
			printf(">>> ");
			fflush(stdout);
		} else
			break;
	}
	if (p == NULL) {
		clearerr(stdin);

		if (AllConns == NULL) {
			printf("\n\n");
			terminal_mode(TERMINAL_COOKED);
			exit(0);
		} else
			printf("<Ctrl-D>\n");
	}
	flags &= ~FLAGS_CMD_MODE;

	printf("\n"
		"Press <Ctlr-A> for command mode\n"
		"> ");
	fflush(stdout);
	terminal_mode(TERMINAL_RAW);
}

#ifdef HAVE_SOLARIS_PRIVS
/* Solaris: retain sys_admin only for cross-session TIOCSTI. */
static priv_set_t *idle_privs, *input_privs;

static int init_privileges(void) {
	idle_privs = priv_allocset();
	input_privs = priv_allocset();
	if (idle_privs == NULL || input_privs == NULL) {
		perror("priv_allocset");
		return -1;
	}
	if (getppriv(PRIV_PERMITTED, input_privs) == -1) {
		perror("getppriv");
		return -1;
	}
	if (!priv_ismember(input_privs, PRIV_SYS_ADMIN)) {
		fprintf(stderr, "pconsole requires the sys_admin privilege\n");
		return -1;
	}

	/* Keep only permitted basic privileges active and inheritable. */
	priv_basicset(idle_privs);
	priv_intersect(input_privs, idle_privs);
	priv_copyset(idle_privs, input_privs);
	if (priv_addset(input_privs, PRIV_SYS_ADMIN) == -1 ||
	    setppriv(PRIV_SET, PRIV_EFFECTIVE, idle_privs) == -1 ||
	    setppriv(PRIV_SET, PRIV_INHERITABLE, idle_privs) == -1 ||
	    setppriv(PRIV_SET, PRIV_PERMITTED, input_privs) == -1) {
		perror("initializing privileges");
		return -1;
	}
	return 0;
}
#endif

static int set_input_privilege(int enable) {
#ifdef HAVE_SOLARIS_PRIVS
	return setppriv(PRIV_SET, PRIV_EFFECTIVE, enable ? input_privs : idle_privs);
#else
	return seteuid(enable ? 0 : getuid());
#endif
}

static void privilege_error(const char *what) {
	perror(what);
	terminal_mode(TERMINAL_COOKED);
	exit(EXIT_FAILURE);
}

int put_conn(Conn *c, char kar) {
int err, saved_errno;
sigset_t blocked, previous;

	errno = 0;
	if (c == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Signal handlers must not run with elevated privileges. */
	if (sigfillset(&blocked) == -1 ||
	    sigprocmask(SIG_BLOCK, &blocked, &previous) == -1)
		privilege_error("blocking signals");
	if (set_input_privilege(1) == -1)
		privilege_error("enabling terminal input privilege");

	/* simulate terminal input */
	err = ioctl(c->fd, TIOCSTI, &kar);
	saved_errno = errno;

	/* Avoid running cleanup with elevated privileges if the drop fails. */
	if (set_input_privilege(0) == -1)
		_exit(EXIT_FAILURE);
	if (sigprocmask(SIG_SETMASK, &previous, NULL) == -1)
		privilege_error("restoring signals");

	if (err == -1) {
		fprintf(stderr, "\nioctl() : %s\n", strerror(saved_errno));
		errno = saved_errno;
		return -1;
	}
	return 0;
}

void pconsole(void) {
int key, typed = 0;
char kar;
Conn *c, *c_next;

	if (AllConns == NULL)
		command_mode();										/* start in command mode */
	else {
		printf("\n"
			"Press <Ctlr-A> for command mode\n"
			"> ");
		fflush(stdout);
		terminal_mode(TERMINAL_RAW);
	}
	while(read(fileno(stdin), &kar, 1) > 0) {
		key = kar & 0xff;
		if (key == 1) {										/* Ctrl-A => command mode */
			printf("<Ctrl-A>\n");
			command_mode();
			continue;
		}
		if (key == KEY_CTRL('S')) {							/* Ctrl-S => toggle echo */
			printf("<Ctrl-S> ");
			cmd_echo(NULL);

			printf("> ");
			fflush(stdout);
			typed = 0;
			continue;
		}
		if (key == '\r' || key == '\n') {					/* return */
			printf("\n> ");
			fflush(stdout);
			typed = 0;
		} else {
			if (flags & FLAGS_ECHO) {
				if (key == 0x7f || key == '\b') {			/* backspace */
					if (typed) {
						printf("\b \b");
						fflush(stdout);
						typed--;
					}
				} else {
					if (key >= ' ' && key <= '~') {
						fputc(key, stdout);
						typed++;
					} else {
						switch(key) {
							case 0x1b:
								printf("<Esc>");
								break;

							case '\t':
								printf("<Tab>");
								break;

							default:
								printf("<Ctrl-%c>", key - 1 + 'A');
						}
						printf("\n> ");
						typed = 0;
					}
					fflush(stdout);
				}
			}
		}
/*
	put character in everyones input buffer
*/
		for(c = AllConns; c != NULL; c = c_next) {
			c_next = c->next;

			if (c->fd > 0) {
				if (put_conn(c, kar) == -1) {
					if (c->hostname != NULL)
						printf("detaching from %s#%s\n", c->hostname, c->dev);
					else
						printf("detaching from %s\n", c->dev);
					remove_Conn(c);
					destroy_Conn(c);
				}
			}
		}
		if (AllConns == NULL)
			command_mode();
	}
}

RETSIGTYPE sig_exit(int sig) {
	cmd_exit(NULL);
	exit(127 + sig);				/* never reached... but hey */
}

int main(int argc, char **argv) {
#ifdef HAVE_SOLARIS_PRIVS
	if (init_privileges() == -1)
		return EXIT_FAILURE;
#else
	if (geteuid()) {
		fprintf(stderr, "You must be root to run this program or this program should be setuid root.\n");
		return -1;
	}
#endif
	if (seteuid(getuid())) {				/* drop root privs */
		fprintf(stderr, "failed to drop root privileges\n");
		exit(-1);
	}
	if (!isatty(fileno(stdin))) {
		fprintf(stderr, "pconsole: not a tty\n");
		return -1;
	}
	printf("pconsole WJ101\n");

	signal(SIGTERM, sig_exit);
	signal(SIGINT, sig_exit);

	if (argc > 1)
		cmd_attach(&argv[1]);

	pconsole();
	cmd_exit(NULL);
	return 0;
}

/* EOB */
