-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- Apps with sexual content stay off the public works list. Their reports are
-- kept as they are; only the view leaves them out. One row is the start of a
-- package name, in lower case, so a developer's later apps are out as well.

create table public.works_hidden (
    package_prefix text primary key check (package_prefix = lower(package_prefix) and package_prefix <> '')
);

comment on table public.works_hidden is
    'Starts of package names that works_list leaves out (apps with sexual content). Private.';

alter table public.works_hidden enable row level security;
revoke all on table public.works_hidden from public, anon, authenticated;

insert into public.works_hidden (package_prefix) values
    ('com.umemaro3d.'),
    ('com.dixy.playwith');

-- As in 20261201011500_works_install_id.sql, without the hidden packages.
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
where not exists (
    select 1 from public.works_hidden
    where starts_with(lower(votes.game ->> 'package'), package_prefix)
)
group by
    game ->> 'label', game ->> 'package', game ->> 'version', verdict,
    phone ->> 'model', phone ->> 'android', app ->> 'version', app ->> 'mode';
