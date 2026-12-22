//! The decompilations' latest progress from the OpenRAC site, fetched at the launcher's start.
//!
//! The page asks for it (`sync_progress_from_web` in `src-tauri/src/lib.rs`) when its own fetch of
//! the site is refused by the content security policy (docs/ARCHITECTURE.md, Security). One
//! request: the site's feed ([`catalog::OPENRAC_PROGRESS`]), which openrac.dev builds from each
//! project's own report. The figures of the projects the checkout's versions name are kept in the
//! launcher's progress copy ([`catalog::update_progress_from_site`]); offline, that copy is read as
//! it was.
//!
//! The request goes through [`Fetch`]: [`QuickCurl`] in the launcher, an answer from memory in the
//! tests, so no test needs the network.
//!
//! [`QuickCurl`]: crate::remote::QuickCurl

use std::path::Path;

use crate::catalog;
use crate::remote::Fetch;

/// Fetches the site's feed and keeps the figures of the projects the checkout `root`'s versions
/// name in `cache` (the launcher's progress copy). An error when the feed cannot be fetched or
/// read (`cache` is then left as it was) or the figures cannot be kept.
pub fn sync(root: &Path, cache: &Path, fetch: &dyn Fetch) -> Result<(), String> {
    let feed = fetch
        .get(catalog::OPENRAC_PROGRESS, false)
        .ok()
        .and_then(|bytes| String::from_utf8(bytes).ok())
        .ok_or_else(|| format!("{} could not be fetched", catalog::OPENRAC_PROGRESS))?;
    catalog::update_progress_from_site(root, cache, &feed).map(|_| ())
}

#[cfg(test)]
mod tests {
    use std::cell::RefCell;
    use std::collections::BTreeMap;

    use super::*;

    /// Answers from memory, and remembers what was asked.
    #[derive(Default)]
    struct Site {
        pages: BTreeMap<String, Vec<u8>>,
        asked: RefCell<Vec<String>>,
    }

    impl Fetch for Site {
        fn get(&self, url: &str, api: bool) -> Result<Vec<u8>, String> {
            assert!(!api, "openrac.dev is not GitHub's API");
            self.asked.borrow_mut().push(url.to_string());
            self.pages.get(url).cloned().ok_or_else(|| format!("{url}: not found"))
        }
    }

    /// A checkout with Size Matters' US version, which names its project.
    fn checkout() -> tempfile::TempDir {
        let dir = tempfile::tempdir().unwrap();
        let game = dir.path().join("games/rac5");
        std::fs::create_dir_all(&game).unwrap();
        std::fs::write(
            game.join("game.json"),
            r#"{"id": "rac5", "title": "Size Matters", "versions": {
                "ntsc": {"region": "NTSC-U", "serial": "SCUS_976.15", "bytematch": "OpenRAC/rac5-sm-decomp"},
                "pal": {"region": "PAL", "serial": "SCES_550.19"}}}"#,
        )
        .unwrap();
        dir
    }

    const FEED: &str = r#"{"projects": [
        {"id": "sm", "repository": "https://git.openrac.dev/OpenRAC/rac5-sm-decomp",
         "progress": {"codePercent": 60.6, "code": {"done": 3136904, "total": 5176808},
                      "functions": {"done": 11757, "total": 13047}}}
    ]}"#;

    #[test]
    fn one_request_and_the_figures_are_kept() {
        let root = checkout();
        let mut site = Site::default();
        site.pages.insert(catalog::OPENRAC_PROGRESS.into(), FEED.into());
        let mine = tempfile::tempdir().unwrap();
        let cache = mine.path().join("progress.json");

        sync(root.path(), &cache, &site).unwrap();

        assert_eq!(*site.asked.borrow(), [catalog::OPENRAC_PROGRESS]);
        let catalog = catalog::load_with(root.path(), Some(&cache)).unwrap();
        let ntsc = catalog.version("rac5/ntsc").unwrap().progress.as_ref().unwrap();
        assert_eq!((ntsc.matched_code, ntsc.total_code), (3136904, 5176808));
        assert_eq!((ntsc.matched_functions, ntsc.total_functions), (Some(11757), Some(13047)));
        // The PAL version names no project: it takes none of the US figures.
        assert!(catalog.version("rac5/pal").unwrap().progress.is_none());
    }

    #[test]
    fn offline_the_kept_copy_stays() {
        let root = checkout();
        let mine = tempfile::tempdir().unwrap();
        let cache = mine.path().join("progress.json");
        std::fs::write(&cache, "{\"kept\": true}").unwrap();

        let site = Site::default();
        assert!(sync(root.path(), &cache, &site).is_err());
        assert_eq!(*site.asked.borrow(), [catalog::OPENRAC_PROGRESS], "nothing more is asked");
        assert_eq!(std::fs::read_to_string(&cache).unwrap(), "{\"kept\": true}");
    }

    #[test]
    fn a_feed_that_is_not_text_or_json_counts_as_not_fetched() {
        let root = checkout();
        let mine = tempfile::tempdir().unwrap();
        let cache = mine.path().join("progress.json");
        let mut site = Site::default();
        site.pages.insert(catalog::OPENRAC_PROGRESS.into(), vec![0xff, 0xfe]);
        assert!(sync(root.path(), &cache, &site).is_err());
        site.pages.insert(catalog::OPENRAC_PROGRESS.into(), b"<html>maintenance</html>".to_vec());
        assert!(sync(root.path(), &cache, &site).is_err());
        assert!(!cache.exists());
    }
}
