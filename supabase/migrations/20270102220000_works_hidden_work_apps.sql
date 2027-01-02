-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- Two work apps that only a small group of people uses: a public row with a phone model could point at one of them.

insert into public.works_hidden (package_prefix) values
    ('direction.gaoguantong'),
    ('cn.com.egova.')
on conflict do nothing;
