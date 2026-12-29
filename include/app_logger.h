#pragma once

// While set, submitStoredLogs() keeps the logs for later: the last fetch couldn't connect, so an upload
// would only stall for its whole timeout.
void holdStoredLogs(bool hold);

// Uploads the logs stored in NVS to /api/log.
void submitStoredLogs(void);
