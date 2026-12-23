# Normal day: full tables

Made by `scripts/bench/tab-showcase/normal_day_report.py`. Memory is PSS plus swapped-out memory over all of a browser's processes. GB is 1024³ bytes. CPU is in percent of one core.

## Memory and CPU

| | Ravel | Helium |
| --- | --- | --- |
| Reading an article, nothing else happening (the everyday number) | **1.52 GB** (0.86 GB in RAM + 0.66 GB swapped), CPU **4.44%**, 17 processes | **3.07 GB** (2.67 GB in RAM + 0.40 GB swapped), CPU **1.40%**, 57 processes |
| Watching the video | **1.65 GB** (1.38 GB in RAM + 0.27 GB swapped), CPU **17.98%**, 17 processes | **3.19 GB** (2.79 GB in RAM + 0.40 GB swapped), CPU **17.79%**, 57 processes |
| As the first row, after the 30 quiet tabs were put to sleep by hand (Helium only) | – | **1.58 GB** (1.49 GB in RAM + 0.09 GB swapped), CPU **2.35%**, 21 processes |
| During the ordinary use, average | 2.38 GB, CPU 20.3% | 2.99 GB, CPU 10.0% |
| Highest reading (one every 30 s) | 4.48 GB | 3.19 GB |

## The same memory, counted as if no other program shared it

PSS splits shared pages with every process that maps them. The owner's own Ravel and RunicOS's own Helium come from the same packages, so they lower the test browser's PSS. Here each file page counts once and in full.

| | Ravel | Helium |
| --- | --- | --- |
| Reading an article, nothing else happening (the everyday number) | 1.53 GB | 3.10 GB |
| Watching the video | 1.66 GB | 3.22 GB |
| As the first row, after the 30 quiet tabs were put to sleep by hand (Helium only) | – | 1.61 GB |

## Which tabs slept

| | Ravel | Helium |
| --- | --- | --- |
| Reading an article, nothing else happening (the everyday number) | quiet: 30 unloaded; busy: video frozen, feed frozen, app frozen, article active | quiet: 30 frozen; busy: video awake, feed awake, app awake, article awake |
| Watching the video | quiet: 30 unloaded; busy: video active, feed frozen, app awake, article awake | quiet: 5 awake, 25 frozen; busy: video awake, feed awake, app awake, article awake |
| As the first row, after the 30 quiet tabs were put to sleep by hand (Helium only) | – | quiet: 1 frozen, 29 unloaded; busy: video awake, feed frozen, app frozen, article awake |

## Where the background CPU went

| | Ravel | Helium |
| --- | --- | --- |
| CPU seconds by process | .ladybird-rende 8.51, .ladybird-gpu-w 3.6, .ravel-shell-wr 1.2, .ladybird-audio 0.01 | helium 4.21 |

## Can the runs be trusted

| | Ravel | Helium |
| --- | --- | --- |
| Finished | yes | yes |
| Minutes | 57.7 | 62.9 |
| Video played and paused, per round | 7 of 8 | 7 of 8 |
| Video playing during its window | True | True |
| Video paused in the background window | True | True |
| Scrolls, clicks and keys that failed | 0 of 1672 | 0 of 1672 |
| Cut off from the owner's session | start: yes, after use: yes, end: yes | start: yes, after use: yes, end: yes |
| Other programs' CPU, average (highest 10 s), background window | 56% (134%) | 45% (130%) |
| Least memory available on the PC | 16.95 GB | 18.02 GB |
| Version | Ravel nmbvp1ccli59mb06vnfq2rpbds5mkyqv-ravel-0.1.0 | Chrome/155.0.8059.39 |
| Harness | c162c365a948 | c162c365a948 |

## The pages, as each browser named them

A page can have its normal title and still show a wall. The README says which pages differed on the screenshots.

| # | Page | Ravel | Helium |
| --- | --- | --- | --- |
| 1 | Wikipedia: Main Page | Wikipedia, the free encyclopedia | Wikipedia, the free encyclopedia |
| 2 | Google | Google | Google |
| 3 | BBC News | BBC News - Breaking news, video and the latest top stories from the U. | BBC News - Breaking news, video and the latest top stories from the U. |
| 4 | GitHub: Ladybird | GitHub - LadybirdBrowser/ladybird: Truly independent web browser · Git | GitHub - LadybirdBrowser/ladybird: Truly independent web browser · Git |
| 5 | MDN: JavaScript | JavaScript / MDN | JavaScript / MDN |
| 6 | Amazon | Amazon.com. Spend less. Smile more. | Amazon.com |
| 7 | Hacker News | Hacker News | Hacker News |
| 8 | DuckDuckGo | DuckDuckGo - Protection. Privacy. Peace of mind. | DuckDuckGo - Protection. Privacy. Peace of mind. |
| 9 | The Guardian | Latest news, sport and opinion from the Guardian | Latest news, sport and opinion from the Guardian |
| 10 | Python docs | Python 3.15.3 documentation | Python 3.15.3 documentation |
| 11 | CNN | Breaking News, Latest News and Videos / CNN | Breaking News, Latest News and Videos / CNN |
| 12 | GitHub: Linux kernel | GitHub - torvalds/linux: Linux kernel source tree · GitHub | GitHub - torvalds/linux: Linux kernel source tree · GitHub |
| 13 | Rust Book | The Rust Programming Language - The Rust Programming Language | The Rust Programming Language - The Rust Programming Language |
| 14 | AP News | Associated Press News: Breaking News, Latest Headlines and Videos / AP | Associated Press News: Breaking News, Latest Headlines and Videos / AP |
| 15 | IMDb | IMDb: Ratings, Reviews, and Where to Watch the Best Movies & TV Shows | Let's confirm you are human |
| 16 | NPR | NPR - Breaking News, Analysis, Music, Arts & Podcasts : NPR | NPR - Breaking News, Analysis, Music, Arts & Podcasts : NPR |
| 17 | The Verge | The Verge | The Verge |
| 18 | Internet Archive | Internet Archive: Digital Library of Free & Borrowable Texts, Movies,  | Internet Archive: Digital Library of Free & Borrowable Texts, Movies,  |
| 19 | Al Jazeera | Breaking News, World News and Video from Al Jazeera | Breaking News, World News and Video from Al Jazeera |
| 20 | GitHub: Trending | Trending repositories on GitHub today · GitHub | Trending repositories on GitHub today · GitHub |
| 21 | Ars Technica | Ars Technica - Serving the Technologist since 1998. News, reviews, and | Ars Technica - Serving the Technologist since 1998. News, reviews, and |
| 22 | Go docs | Documentation - The Go Programming Language | Documentation - The Go Programming Language |
| 23 | Weather.com | National and Local Weather Radar, Daily Forecast, Hurricane and inform | National and Local Weather Radar, Daily Forecast, Hurricane and inform |
| 24 | IKEA | Shop Affordable Home Furnishings & Home Goods - IKEA | Shop Affordable Home Furnishings & Home Goods - IKEA |
| 25 | React | React | React |
| 26 | Arch Wiki | ArchWiki | ArchWiki |
| 27 | TechCrunch | TechCrunch / Startup and Technology News | TechCrunch / Startup and Technology News |
| 28 | Allrecipes | Allrecipes / Recipes, How-Tos, Videos and More | Allrecipes / Recipes, How-Tos, Videos and More |
| 29 | Phoronix | Linux Hardware Reviews & Performance Benchmarks, Open-Source News - Ph | Linux Hardware Reviews & Performance Benchmarks, Open-Source News - Ph |
| 30 | Airbnb | Airbnb / Vacation rentals, cabins, beach houses, & more | Airbnb / Vacation rentals, cabins, beach houses, & more |
| 31 | Vimeo: Sintel | Sintel (2009) - Full Film / Videos & Movies on Vimeo | Sintel (2009) - Full Film / Videos & Movies on Vimeo |
| 32 | DEV Community | DEV Community | DEV Community |
| 33 | StackEdit | StackEdit | StackEdit |
| 34 | Wikipedia: Linux | Linux - Wikipedia | Linux - Wikipedia |
