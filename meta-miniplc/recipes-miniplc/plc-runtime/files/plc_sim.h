/* Simulator and test runner around plc_exec. Never touches real I/O. */
#ifndef PLC_SIM_H
#define PLC_SIM_H

#include "plc_compile.h"

/* Run project.tests against the compiled result. Adds "tests" and "testsOk" to
 * the report. */
void plc_run_tests(struct json_object *project, plc_result_t *r);
/* Interactive simulation: one JSON command per line on stdin, one reply per line
 * on stdout. Returns at end of input. */
int plc_simulate(plc_result_t *r);

#endif
