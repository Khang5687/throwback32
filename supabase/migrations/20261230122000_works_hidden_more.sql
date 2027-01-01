-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- Two more makers of apps with sexual content (20261225115000_works_hidden.sql). com.dixy. covers all of that maker's
-- apps, not only the ones of the first list.

insert into public.works_hidden (package_prefix) values
    ('com.hotpinkandannue.'),
    ('com.dixy.')
on conflict do nothing;
