-- Throwback32 file, GPL-3.0-or-later; see LICENSE.
--
-- Two more makers of apps with sexual content (20261225115000_works_hidden.sql), and Throwback32 itself, which a
-- player added to itself.

insert into public.works_hidden (package_prefix) values
    ('com.washaanimations.'),
    ('com.nglfactory.'),
    ('dev.throwback32')
on conflict do nothing;
