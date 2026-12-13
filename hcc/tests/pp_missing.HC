/* pp_missing.HC -- a missing #include target must be a diagnostic.
 *
 * The name below does not exist anywhere the preprocessor looks, so lexing this
 * file has to fail with "cannot find". Nothing here is executed.
 */
#include "this_header_does_not_exist_anywhere.HC"
