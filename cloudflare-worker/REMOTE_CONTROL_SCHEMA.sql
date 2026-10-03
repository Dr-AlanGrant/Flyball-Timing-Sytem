-- Flyball timing remote-control tables.
-- Run once in the SAME D1 database already bound to the timing Worker.

CREATE TABLE IF NOT EXISTS device_live (
  device_id TEXT PRIMARY KEY,
  unit INTEGER NOT NULL DEFAULT 1,
  device_name TEXT NOT NULL DEFAULT '',
  event_id TEXT NOT NULL DEFAULT '',
  fw TEXT NOT NULL DEFAULT '',
  state INTEGER NOT NULL DEFAULT 0,
  left_ready INTEGER NOT NULL DEFAULT 0,
  right_ready INTEGER NOT NULL DEFAULT 0,
  winner INTEGER NOT NULL DEFAULT -1,
  rssi INTEGER,
  pending INTEGER NOT NULL DEFAULT 0,
  payload TEXT NOT NULL DEFAULT '{}',
  last_seen TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE TABLE IF NOT EXISTS device_commands (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  device_id TEXT NOT NULL,
  command TEXT NOT NULL,
  created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
  delivered_at TEXT,
  ack_at TEXT,
  result TEXT
);

CREATE INDEX IF NOT EXISTS idx_device_commands_pending
ON device_commands(device_id, ack_at, id);
