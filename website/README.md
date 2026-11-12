# BLSE website

The documentation website, built from this repository's `README.md` and `docs/`. It is published at
https://blse-docs.pages.dev by Cloudflare Pages, which builds it on every push to `main`.

Cloudflare Pages settings: root directory `website`, build command `npm ci && npm run build`, build output
directory empty (the pages are written into `website/`).

Local preview:

```sh
cd website
npm ci           # once
npm run build    # writes index.html, docs/ and the generated assets here (they are not committed)
```

Then open `index.html`, or serve the folder (`python -m http.server`) so the section search can load.
