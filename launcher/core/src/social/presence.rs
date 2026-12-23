//! A single batch refresh per minute, independent of the wall clock.
use std::time::{Duration, Instant};

#[derive(Clone, Default)]
pub(super) struct Batch(Option<Instant>);

impl Batch {
    pub fn due(&self, now: Instant) -> bool {
        self.0.is_none_or(|previous| now.saturating_duration_since(previous) >= Duration::from_secs(60))
    }

    pub fn sent(&mut self, now: Instant) {
        self.0 = Some(now);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clock_changes_do_not_accelerate_polls() {
        let now = Instant::now();
        let mut batch = Batch::default();
        assert!(batch.due(now));
        batch.sent(now);
        assert!(!batch.due(now - Duration::from_secs(2)));
        assert!(!batch.due(now + Duration::from_secs(59)));
        assert!(batch.due(now + Duration::from_secs(60)));
    }
}
