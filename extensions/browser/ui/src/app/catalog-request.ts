// One per catalog/library per document. Host callbacks can replay synchronously
// before the next render, so request ownership cannot depend on reducer state.
export class CatalogRequest {
  private revision = 0;
  private needed = true;
  private firstRequest = true;
  private pending = false;
  private hidden = false;
  private retries = 0;
  private timer?: number;

  constructor(
    private readonly send: (newDocument: boolean) => void,
    private readonly started: () => void,
    private readonly failed: () => void,
    private readonly receiving: () => boolean,
    private readonly retryMs: number,
    private readonly maxRetries: number,
  ) {}

  ensure(): void {
    if (!this.needed || this.pending || this.hidden) return;
    this.pending = true;
    this.retries = 0;
    this.started();
    // A document reloaded mid-stream can already see chunks intended for its
    // predecessor. Its first request must obtain the whole document.
    if (this.firstRequest || !this.receiving()) {
      const newDocument = this.firstRequest;
      this.firstRequest = false;
      this.send(newDocument);
    }
    this.schedule();
  }

  refresh(): void {
    this.needed = true;
    this.ensure();
  }

  expectRevision(revision: number): void {
    if (revision > this.revision) {
      this.revision = revision;
      this.needed = true;
    }
    this.ensure();
  }

  receive(rawRevision: unknown): boolean {
    const revision = typeof rawRevision === "number" && Number.isSafeInteger(rawRevision) && rawRevision > 0 ? rawRevision : 0;
    // A delayed response from before a reload cannot satisfy the new publication.
    if (revision < this.revision) return false;
    this.revision = revision;
    this.needed = false;
    this.cancel();
    return true;
  }

  hide(interrupted: boolean): void {
    this.hidden = true;
    this.needed ||= interrupted;
    this.cancel();
  }

  show(): void {
    this.hidden = false;
    this.ensure();
  }

  cancel(): void {
    window.clearTimeout(this.timer);
    this.timer = undefined;
    this.pending = false;
  }

  private schedule(): void {
    if (!this.pending || this.maxRetries === 0) return;
    this.timer = window.setTimeout(() => {
      if (!this.receiving()) {
        if (this.retries >= this.maxRetries) {
          this.cancel();
          this.failed();
          return;
        }
        ++this.retries;
        this.send(false);
      }
      this.schedule();
    }, this.retryMs);
  }
}
