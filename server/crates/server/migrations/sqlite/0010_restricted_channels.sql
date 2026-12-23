-- Channels only those get into who are allowed to join that very channel, by a rule for their group
-- or for themselves. Being allowed to join everywhere is not enough. Everything else counts as
-- usual there, unlike in private channels, which do not inherit anything.
ALTER TABLE channel ADD COLUMN restricted BOOLEAN NOT NULL DEFAULT FALSE;
