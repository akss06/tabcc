-- Runs on SQLite, which this page has just compiled from its C source.
-- (The monster counts are made-up sample data.)
create table lumps(name text primary key, map int, monsters int);
insert into lumps values
  ('E1M1', 1, 6), ('E1M2', 2, 49), ('E1M3', 3, 53), ('E1M4', 4, 47), ('E1M5', 5, 60);

select name, monsters, sum(monsters) over (order by map) as running,
       printf('%.1f%%', 100.0 * monsters / sum(monsters) over ()) as share
from lumps;

with recursive seed(v) as (select 1 union all select v + 1 from seed where v < 300),
collatz(n, steps, start) as (
  select v, 0, v from seed
  union all
  select case when n % 2 then 3 * n + 1 else n / 2 end, steps + 1, start from collatz where n <> 1
)
select start, max(steps) as steps from collatz group by start order by steps desc limit 5;

create virtual table notes using fts5(body);
insert into notes values ('a compiler that compiles itself'), ('a game from 1993'), ('compiled in a browser tab');
select body from notes where notes match 'compil*';

select json_group_array(name) as maps from lumps where monsters > 48;
pragma integrity_check;
