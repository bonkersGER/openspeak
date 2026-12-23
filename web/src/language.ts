// The language of the pages, which is that of the browser.

export const german = navigator.language.toLowerCase().startsWith("de");
export const locale = german ? "de" : "en";
document.documentElement.lang = locale;

/// Texts are written in English where they are used. What this returns only accepts those in the
/// table, so a missing translation fails the build.
export const translator =
  <Table extends Record<string, string>>(table: Table) =>
  (text: keyof Table & string, values: Record<string, string | number> = {}): string => {
    const template: string = german ? table[text]! : text;
    return template.replace(/\{(\w+)\}/g, (all, name: string) => String(values[name] ?? all));
  };
