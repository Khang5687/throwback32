-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- The crash reports the app sends (CrashReports.send): one row per report,
-- one column per key of CrashReport.toJson (schema 1), so PostgREST takes the
-- JSON body as it is. The app holds only the publishable key, which acts as
-- the anon role: it may insert a report and nothing else. It cannot read,
-- change or delete any report, its own included. Reading is for the
-- project's owner (the dashboard or the secret key, which skip RLS).

create table public.crash_reports (
    -- 8 upper-case hex digits, made on the phone (CrashReports.newId).
    id text primary key check (id ~ '^[0-9A-F]{8}$'),
    schema integer not null check (schema >= 1),
    -- {package, label, version}
    game jsonb not null check (jsonb_typeof(game) = 'object'),
    -- {version, version_code, commit, channel, build_tag}
    app jsonb not null check (jsonb_typeof(app) = 'object'),
    -- {maker, brand, model, android, sdk, page_size, soc}
    phone jsonb not null check (jsonb_typeof(phone) = 'object'),
    -- {kind, signal, point, exit_reason, time, play_seconds[, process]}
    crash jsonb not null check (jsonb_typeof(crash) = 'object'),
    -- The guest's frames and the last lines of the container's log, redacted
    -- on the phone (CrashRedaction).
    frames jsonb not null default '[]' check (jsonb_typeof(frames) = 'array'),
    log jsonb not null default '[]' check (jsonb_typeof(log) = 'array'),
    -- The user's own words; the app stops at 500 characters.
    note text not null default '' check (char_length(note) <= 500),
    received_at timestamptz not null default now(),
    -- A whole report stays under 64 KiB. The app fits its log into 40 KB
    -- (CrashReportBuilder.LOG_BYTES), which leaves over 20 KB for the rest.
    constraint crash_reports_size check (
        octet_length(id) + octet_length(game::text) + octet_length(app::text)
            + octet_length(phone::text) + octet_length(crash::text)
            + octet_length(frames::text) + octet_length(log::text)
            + octet_length(note) <= 65536
    )
);

comment on table public.crash_reports is
    'Throwback32 crash reports (app schema 1). The publishable key may insert only.';

create index crash_reports_received_at on public.crash_reports (received_at desc);
create index crash_reports_game on public.crash_reports ((game ->> 'package'));

alter table public.crash_reports enable row level security;

-- Supabase grants every new table in public to anon and authenticated;
-- take that back and give anon the insert of the report's own columns only
-- (received_at stays the server's).
revoke all on table public.crash_reports from public, anon, authenticated;
grant insert (id, schema, game, app, phone, crash, frames, log, note)
    on table public.crash_reports to anon;

create policy crash_reports_insert on public.crash_reports
    for insert to anon
    with check (true);
