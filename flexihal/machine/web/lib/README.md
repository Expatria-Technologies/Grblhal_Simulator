`three.min.js` has the parts of [three.js](https://threejs.org) 0.188.0 (MIT License,
Copyright © 2010-2026 three.js authors) that `machine.js` uses, joined with
[esbuild](https://esbuild.github.io) so that the page works without internet access.
To use another part, or another version:

```
npm install three@0.188.0 esbuild
npx esbuild entry.js --bundle --minify --format=esm --legal-comments=inline --outfile=three.min.js
```

`entry.js` is one `export { ... } from 'three';` with the names that `machine.js` and `altmill.js` import, and
`export { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';`
