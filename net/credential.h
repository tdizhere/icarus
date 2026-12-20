#ifndef ICARUS_CREDENTIAL_H
#define ICARUS_CREDENTIAL_H

#include <stddef.h>

/* Environment takes precedence over the current user's Windows credential. */
int ic_credential_load(char *key, size_t cap);
int ic_credential_setup(void);

#endif
