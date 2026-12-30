-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- The log a player may add to a "partly" or "does not work" answer: the lines
-- of that game's last run, redacted on the phone (CrashRedaction), as a JSON
-- array of strings like crash_reports.log. The app sends it only when the
-- player ticked "Add the log"; every other row, and every row of an app from
-- before, has none.
--
-- Private like the note: anon may insert the column and not read it, and
-- works_list names its columns, so it does not show it.

alter table public.works_reports
    -- The app fits the log into 40 KB (CrashReportBuilder.LOG_BYTES); the
    -- row's other columns keep their own 8 KiB (works_reports_size).
    add column log jsonb check (jsonb_typeof(log) = 'array' and octet_length(log::text) <= 49152);

comment on column public.works_reports.log is
    'Log of the game''s last run, redacted on the phone; null unless the player added it. Private.';

comment on table public.works_reports is
    'Throwback32 works reports (app schema 1 and 2). The publishable key may insert only. Notes, install ids and logs are private.';

grant insert (log) on table public.works_reports to anon;
