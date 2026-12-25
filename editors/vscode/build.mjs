import { build } from "esbuild";
import { readFile, readdir, writeFile } from "node:fs/promises";

const result = await build({
  entryPoints: ["extension.cjs"],
  outfile: "dist/extension.js",
  platform: "node",
  target: "node18",
  external: ["vscode"],
  bundle: true,
  minify: true,
  metafile: true
});

// Collect notices only for packages that actually entered the bundle.
const packages = new Set();
for (const input of Object.keys(result.metafile.inputs)) {
  const pkg = input.match(/^.*node_modules\/(?:@[^/]+\/)?[^/]+/);
  if (pkg) packages.add(pkg[0]);
}
const notices = [];
for (const path of [...packages].sort()) {
  const { name, version } = JSON.parse(await readFile(path + "/package.json", "utf8"));
  const files = (await readdir(path)).filter(f => /^(license|thirdpartynotices)(\..+)?$/i.test(f));
  if (!files.length) throw new Error("Missing license for " + name);
  notices.push(name + " " + version);
  for (const file of files.sort()) notices.push(await readFile(path + "/" + file, "utf8"));
}
await writeFile("dist/ThirdPartyNotices.txt", notices.join("\n\n"));
