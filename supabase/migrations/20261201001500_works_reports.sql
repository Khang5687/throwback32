-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- The works list: one row per "this game works / partly works / does not
-- work" report the app sends. Same pattern as crash_reports: the app holds
-- only the publishable key (the anon role), which may insert a report and
-- nothing else. It cannot read, change or delete any row, its own included.
--
-- The public list is the view works_list. Anon may select from it and
-- nothing else here. The view shows only: game label, package and version,
-- verdict, phone model, Android version, Throwback32 version, mode, how many
-- reports say the same, and the last day one came in. It never shows the
-- note, the id, the maker, the sdk number or the time. One line is one
-- game + game version + phone model + Android + Throwback32 version + mode
-- + verdict. The note is private: the project's owner reads it in the
-- dashboard or with the secret key (both skip RLS).
--
-- The view runs with its owner's rights (not security_invoker), so anon does
-- not need, and does not get, any right on the table itself.
--
-- Count is the number of reports, not of people: the app has no account to
-- count by. Spam is cut by the size checks and by the owner deleting rows.

create table public.works_reports (
    -- 8 upper-case hex digits, made on the phone, like crash_reports.id.
    id text primary key check (id ~ '^[0-9A-F]{8}$'),
    schema integer not null check (schema >= 1),
    -- {package, label, version}
    game jsonb not null check (
        jsonb_typeof(game) = 'object'
        and jsonb_typeof(game -> 'package') = 'string'
        and jsonb_typeof(game -> 'label') = 'string'
        and jsonb_typeof(game -> 'version') = 'string'
        and char_length(game ->> 'package') between 1 and 200
        and char_length(game ->> 'label') <= 100
        and char_length(game ->> 'version') <= 64
    ),
    verdict text not null check (verdict in ('works', 'partly', 'broken')),
    -- {maker, model, android, sdk}
    phone jsonb not null check (
        jsonb_typeof(phone) = 'object'
        and jsonb_typeof(phone -> 'model') = 'string'
        and jsonb_typeof(phone -> 'android') = 'string'
        and char_length(phone ->> 'model') between 1 and 64
        and char_length(phone ->> 'android') between 1 and 16
    ),
    -- {version, mode}; mode is "app" or "module".
    app jsonb not null check (
        jsonb_typeof(app) = 'object'
        and jsonb_typeof(app -> 'version') = 'string'
        and char_length(app ->> 'version') between 1 and 32
        and app ->> 'mode' in ('app', 'module')
    ),
    -- The user's own words, private; the app stops at 300 characters.
    note text not null default '' check (char_length(note) <= 300),
    received_at timestamptz not null default now(),
    -- "player" for reports from the app; "us" for rows the project tested
    -- itself (inserted with the secret key). anon cannot set it.
    source text not null default 'player' check (source in ('player', 'us')),
    -- A whole report stays under 8 KiB.
    constraint works_reports_size check (
        octet_length(id) + octet_length(game::text) + octet_length(verdict)
            + octet_length(phone::text) + octet_length(app::text)
            + octet_length(note) <= 8192
    )
);

comment on table public.works_reports is
    'Throwback32 works reports (app schema 1). The publishable key may insert only. Notes are private.';

create index works_reports_received_at on public.works_reports (received_at desc);
create index works_reports_game on public.works_reports ((game ->> 'package'));

alter table public.works_reports enable row level security;

-- Supabase grants every new table in public to anon and authenticated;
-- take that back and give anon the insert of the report's own columns only
-- (received_at stays the server's).
revoke all on table public.works_reports from public, anon, authenticated;
grant insert (id, schema, game, verdict, phone, app, note)
    on table public.works_reports to anon;

create policy works_reports_insert on public.works_reports
    for insert to anon
    with check (true);

-- The public list. Only these columns; the "day" is the last report's date (UTC).
create view public.works_list as
select
    game ->> 'label' as game_label,
    game ->> 'package' as game_package,
    game ->> 'version' as game_version,
    verdict,
    phone ->> 'model' as phone_model,
    phone ->> 'android' as android,
    app ->> 'version' as throwback32_version,
    app ->> 'mode' as mode,
    count(*) as reports,
    (max(received_at) at time zone 'utc')::date as last_seen,
    bool_or(source = 'us') as tested_by_us
from public.works_reports
group by
    game ->> 'label', game ->> 'package', game ->> 'version', verdict,
    phone ->> 'model', phone ->> 'android', app ->> 'version', app ->> 'mode';

comment on view public.works_list is
    'Public Throwback32 works list: grouped counts only, no note, no id, no raw rows.';

revoke all on table public.works_list from public, anon, authenticated;
grant select on table public.works_list to anon;
