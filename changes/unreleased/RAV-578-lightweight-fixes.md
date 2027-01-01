---
kind: fixed
---
Lightweight reading now handles styled pages, Wikipedia, and large news sites cleanly.

Pages with stylesheets and inline styles now read without starting full page renderers while filtering CSS-hidden and HTML4-hidden text. Local automation also verifies caller identity on every forwarded command, limits signed-out reads to standard HTTPS port 443, and uses accurate tool descriptions and client names.
