// The game page's Frame rate cap row. Its values "0", "1" and "2" are how many refreshes a frame stays on screen, less one; the others have a name.

// The label of a value for a game that gets `rate` refreshes a second.
export const capLabel = (value: string, label: string, rate: number): string =>
  /^[0-2]$/.test(value) ? `${Math.round(rate / (Number(value) + 1))} fps` : label;

// 40 fps and Unlocked: only where Kyty said when the game last ran that the screen can show it (`ok`), or where it is chosen.
export const capOffered = (value: string, chosen: string, ok: boolean): boolean =>
  (value !== "40" && value !== "unlocked") || value === chosen || ok;

// What the chosen value does. Unlocked while something holds it (`held`): nothing, the reason beside it says what the game gets.
export const capText = (option: { value: string; description: string; description_keeps_speed?: string } | undefined, keepsSpeed: boolean, held: boolean): string =>
  option?.value === "unlocked" && held ? "" : (keepsSpeed && option?.description_keeps_speed) || option?.description || "";
