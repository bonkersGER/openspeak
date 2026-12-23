-- The Argon2id hash of a password that leads into a restricted channel, besides the rules for it.
ALTER TABLE channel ADD COLUMN password_hash TEXT;
