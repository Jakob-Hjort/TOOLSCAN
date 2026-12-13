#ifndef TOOLSCAN_APP_H
#define TOOLSCAN_APP_H

#include <stdbool.h>

/* Task-context API for UART and future touch Scan button. Nonblocking.
 * Returns true if queued; false while busy, stopping, printing, or not ready.
 * The owner task resets measurements only after the previous radio has stopped.
 */
bool toolscan_request_scan(void);

#endif
