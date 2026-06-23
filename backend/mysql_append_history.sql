-- Append behaviour: MySQL must allow many rows per pond_id.
--
-- If every new POST replaces the "latest" row, the table often has UNIQUE(pond_id)
-- or PHP used UPDATE/REPLACE. List indexes so you can fix the schema.

SHOW INDEX FROM smart_prawn_parameters;

-- If you see UNIQUE on pond_id alone, remove that constraint (substitute Key_name from output):
-- ALTER TABLE smart_prawn_parameters DROP INDEX your_unique_key_name;

-- Confirm many rows exist for the same pond:
-- SELECT COUNT(*) FROM smart_prawn_parameters WHERE pond_id = 1;
