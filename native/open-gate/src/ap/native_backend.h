/* GPL-3.0. Model-side property writers, before sequence construction. */
#ifndef OG_NATIVE_BACKEND_H
#define OG_NATIVE_BACKEND_H
#include "movie_format.h"

extern const og_native_values og_a7m4_values;
/* Run on the model executor after the request is dequeued. Uses the stock
 * property writers in format -> frame rate -> quality order. This function
 * neither starts a sequence nor claims that hardware has become ready.
 * The replay currently verifies the XAVC S 4K base format (7) only. */
void og_native_write_parameters(const og_movie_config *target);
#endif
