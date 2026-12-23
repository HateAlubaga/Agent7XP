/* Test-only built-in profile: an agent test can never leave localhost through
 * a production fallback key. The production src/builtin_key.c is not linked. */
#include "builtin_key.h"

const unsigned char a7_builtin_key_blob[] = { 0 };
const unsigned int a7_builtin_key_blob_len = 0U;
const char a7_builtin_key_provider[] = "custom";
const char a7_builtin_key_url[] = "";
