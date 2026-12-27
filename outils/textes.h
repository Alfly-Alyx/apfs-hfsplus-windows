/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEXTES_H
#define TEXTES_H
#include <windows.h>

BOOL French(void);                              /* langue de l'utilisateur */
#define T(Fr, En) (French() ? Fr : En)
const char *Translate(const char *Text);        /* messages de core/ : francais, ou anglais */
#endif
