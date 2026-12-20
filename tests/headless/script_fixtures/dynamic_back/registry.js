// A registry that loads its members by import(), each of which imports the
// registry back (test_dynamic_import_back.js).
export const tag = 'registry';
export const helper = (x) => `${tag}:${x}`;
export async function load(name) {
  return import(`./${name}/${name}.js`);
}
