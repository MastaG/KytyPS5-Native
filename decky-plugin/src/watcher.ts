// Who sees Steam now by KytyLink's entry, for whoever sits at the machine: a mark for as long as somebody does, and beside it a message when he comes and when he has gone. One whose network comes and
// goes is not told of again and again: only who is away for a while has left. (No imports: tests/test_link_plugin.py runs it as it is.)
export class Watcher {
  now: string | null = null; // the device's name; null: nobody
  private told: string | null = null; // the last message was that this one is there
  private left: ReturnType<typeof setTimeout> | undefined;
  private marks = new Set<(name: string | null) => void>();

  constructor(private say: (name: string, what: string) => void, private awayMs = 60000) {}

  seen(name: string | null) {
    if (name === this.now) return;
    this.now = name;
    this.marks.forEach((mark) => mark(name));
    clearTimeout(this.left);
    if (name === null) this.left = setTimeout(() => this.gone(), this.awayMs);
    else if (name !== this.told) {
      this.gone(); // another one was there before
      this.told = name;
      this.say(name, "Connected");
    }
  }

  // Calls `mark` at once and at each change. Returns what ends it.
  watch(mark: (name: string | null) => void): () => void {
    this.marks.add(mark);
    mark(this.now);
    return () => void this.marks.delete(mark);
  }

  // Without a word.
  end() {
    clearTimeout(this.left);
    this.told = null;
    this.seen(null);
    clearTimeout(this.left);
  }

  private gone() {
    if (this.told !== null) this.say(this.told, "Disconnected");
    this.told = null;
  }
}
