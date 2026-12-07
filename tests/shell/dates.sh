# date -d and GNU date formats (UTC, fixed dates, so the output is the same everywhere).
date -d @0 -u
date -d @0 -u +%Y-%m-%d_%H:%M:%S
date -u -d '2024-02-29 13:45:10' '+%A %d %B %Y %j %U %u'
date -u -d '2024-01-31 +1 month' +%F
date -u -d '2024-03-10 3 days ago' +%F
date -u -d '2024-03-10T10:20:30Z' +%s
date -u -d '2024-03-10 10:20:30 +0200' +%T
date -u -d 'Jan 5 2024' +%F
date -u -d '5 Jan 2024' +%F
date -u -d '12/25/2023' +%F
date -u -d '20240102' +%F
date -u -d '@1700000000' '+%-d %_m %e|%k|%l|%P|%p|%y|%C|%q|%:z|%::z'
date -u -d '@1700000000' -R
date -u -d '@1700000000' -I
date -u -d '@1700000000' -Iseconds
date -u -d '@1700000000' --rfc-3339=seconds
date -u -d 'Tue Nov 14 22:13:20 UTC 2023' +%s
date -u -d '2023-11-14 3pm' +%T
date -u -d '2023-11-14 next day' +%F
date -u -d '2023-11-14 +2 weeks' +%F
date -u -d '1 year ago 2024-06-01' +%F
date -u -d '2023-11-14 friday' +%F
date -u -d '2023-11-14 next tuesday' +%F
date -u -d '2023-11-14 last tuesday' +%F
date -u -d '@1700000000' '+%10s|%-H|%^a|%#Z|%5N'
date -d 'garbage words' 2>&1; echo "st $?"
date -u -d '1970-01-01 00:00:00 UTC + 1 hour' +%s 2>&1
date -u -d 'friday' +%A; date -u -d 'next friday' +%A; date -u -d 'yesterday' +%s >/dev/null && echo ok
