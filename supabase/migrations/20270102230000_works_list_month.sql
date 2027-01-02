-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- The public works list names the month of the newest answer, not its day: a day and a phone model could point at one
-- player. last_seen stays a date, the first of that month.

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
    date_trunc('month', max(received_at) at time zone 'utc')::date as last_seen,
    bool_or(source = 'us') as tested_by_us
from votes
where not exists (
    select 1 from public.works_hidden
    where starts_with(lower(votes.game ->> 'package'), package_prefix)
)
group by
    game ->> 'label', game ->> 'package', game ->> 'version', verdict,
    phone ->> 'model', phone ->> 'android', app ->> 'version', app ->> 'mode';
