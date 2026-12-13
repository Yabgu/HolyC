/* pp_cycle.HC -- an #include cycle must be reported, not followed forever.
 *
 * This file includes pp_cycle_b.HC, which includes this one again. The
 * preprocessor keeps a stack of the files it is inside, so the second attempt
 * to enter pp_cycle.HC is a diagnostic. Nothing here is executed.
 */
#include "pp_cycle_b.HC"
