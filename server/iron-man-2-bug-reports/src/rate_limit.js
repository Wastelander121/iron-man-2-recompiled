const TRACKED_KEYS = 4096;
const PRUNE_SHARE = 8;

export class RateLimiter {
  constructor(spec, maxKeys = TRACKED_KEYS) {
    this.spec = spec;
    this.maxKeys = maxKeys;
    this.buckets = new Map();
  }

  tokens(key, now) {
    const [tokens, last] = this.buckets.get(key) ?? [this.spec.burst, now];
    return Math.min(this.spec.burst, tokens + (Math.max(0, now - last) / 1000) * this.spec.perSecond);
  }

  allows(key, now) {
    return this.tokens(key, now) >= 1;
  }

  take(key, now) {
    const tokens = this.tokens(key, now);
    if (tokens < 1) return false;
    this.buckets.delete(key);
    if (this.buckets.size >= this.maxKeys) this.prune(now);
    this.buckets.set(key, [tokens - 1, now]);
    return true;
  }

  // Idle keys are as good as new ones. If every key is busy the fullest go, a share at a time, so a flood of new keys
  // cannot hand a throttled key its budget back.
  prune(now) {
    for (const key of [...this.buckets.keys()]) {
      if (this.tokens(key, now) >= this.spec.burst) this.buckets.delete(key);
    }
    if (this.buckets.size < this.maxKeys) return;
    const fullest = [...this.buckets.keys()].map((key) => [key, this.tokens(key, now)]).sort((a, b) => b[1] - a[1]);
    for (const [key] of fullest.slice(0, Math.ceil(this.maxKeys / PRUNE_SHARE))) this.buckets.delete(key);
  }
}

