-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- One vote per install. Works reports from app schema 2 carry install_id: a
-- random UUID v4 the app makes once per install and keeps in its own
-- settings. It is never made from a hardware or account ID (Android ID, IMEI,
-- serial, ad ID); "clear data" or a reinstall makes a new one. Rows from
-- before (app schema 1) have none.
--
-- works_list now counts one vote per (install_id, game package, game
-- version): that install's newest row wins, so a changed answer replaces the
-- old one (verdict, phone, Android, Throwback32 version and mode all come
-- from the newest row). Rows without install_id each count as their own vote,
-- as before. The view never shows install_id, and anon still cannot read the
-- table.

alter table public.works_reports
    add column install_id text check (
        install_id ~ '^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$'
    );

comment on column public.works_reports.install_id is
    'Random UUID v4 made by the app once per install (never a hardware ID); null on rows from app schema 1.';

comment on table public.works_reports is
    'Throwback32 works reports (app schema 1 and 2). The publishable key may insert only. Notes and install ids are private.';

grant insert (install_id) on table public.works_reports to anon;

create index works_reports_vote on public.works_reports
    (install_id, (game ->> 'package'), (game ->> 'version'), received_at desc)
    where install_id is not null;

-- Same columns as before, so the site that reads it needs no change;
-- "reports" now counts votes.
create or replace view public.works_list as
with newest as (
    select distinct on (install_id, game ->> 'package', game ->> 'version')
        game, verdict, phone, app, received_at, source
    from public.works_reports
    where install_id is not null
    order by install_id, game ->> 'package', game ->> 'version', received_at desc, id desc
),
votes as (
    select game, verdict, phone, app, received_at, source from newest
    union all
    select game, verdict, phone, app, received_at, source
    from public.works_reports
    where install_id is null
)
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
from votes
group by
    game ->> 'label', game ->> 'package', game ->> 'version', verdict,
    phone ->> 'model', phone ->> 'android', app ->> 'version', app ->> 'mode';

comment on view public.works_list is
    'Public Throwback32 works list: grouped counts only (one vote per install and game version, newest answer wins), no note, no id, no install id, no raw rows.';

revoke all on table public.works_list from public, anon, authenticated;
grant select on table public.works_list to anon;
