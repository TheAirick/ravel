# Upstream draft: let the embedder decide a download before it is written (RAV-57 M6)

**Not filed yet.** Bird files it. Until then Ravel carries the change as
`pins/ladybird-patches/0001-download-request-hook.patch` (LibWebView only: 3 files, 21 lines added,
2 removed), tested by `tests/ladybird-regressions/download-attribution/run.sh`. This is a feature
request, not a crash, so it uses Ladybird's feature request form, not `bug_report.yml`.

## Duplicate check

Searched on 2026-12-16 with `gh search issues --repo LadybirdBrowser/ladybird`: `multiple downloads`,
`automatic downloads`, `download embedder`, `download destination`, `download flood`,
`default_path_for_downloaded_file`, `blob download`. Nothing asks for this. The nearest are
[#16303](https://github.com/LadybirdBrowser/ladybird/issues/16303) (an unclear error when the
Downloads folder is missing) and [#16457](https://github.com/LadybirdBrowser/ladybird/issues/16457)
(downloads not starting, closed): different problems.

---

## Issue to post

**Title:** LibWebView: let the embedder decide a page's download before it is written (which view, GET or not)

### Summary

A page can start many downloads in a row (a script clicking `<a download>` links, or making
`blob:` files), and every one is saved to the Downloads folder with no question asked. Other
browsers ask once, "This site wants to download multiple files", and remember the answer per
site. Ladybird has no such protection, and an embedder can't build one reliably today.

### Why an embedder can't do it today

`Application::default_path_for_downloaded_file(ByteString const& file)` is the only point where an
embedder learns about a download before it starts, and it only gets the file name. It doesn't know
the download's URL, which view's page started it, or whether the request was a GET.

The embedder can find out the rest later, from `FileDownloader`'s observer. But for a body the
engine already holds (a `blob:` or `data:` link, a response it has fully read), `handle_as_a_download`
starts, writes and finishes the file in one go, before control returns to the event loop. By then
the file is already in the Downloads folder, so cancelling does nothing. A page can save files one
at a time this way, even on a site the user has blocked.

### What would help

Either of these:

1. **A hook.** For example a virtual
   `Application::choose_download_destination(DownloadOrigin const&, URL::URL const&, ByteString const&)`
   that gets the URL, the suggested file name, the private flag, the id of the view whose page started
   the download, and whether the request was a GET. By default it calls `default_path_for_downloaded_file`, so nothing changes for
   embedders that don't use it. An `ECANCELED` error skips the download silently (the code already
   treats `ECANCELED` that way). It would be called where `handle_as_a_download` picks the
   destination (hyperlink downloads, navigation downloads, buffered and service-worker bodies).
   A patch along these lines is about 25 lines, all in LibWebView, and we can share it. (Our patch
   leaves extension downloads, `ExtensionDownloads.cpp`, on the old function; they would need the
   hook too.)
2. **Built-in protection.** A page's first download goes through; more downloads from the same page
   without a click wait for one "This site wants to download multiple files" question, with the answer
   remembered per site.

### Steps to see the problem

1. Serve this page and open it in Ladybird:

   ```html
   <!doctype html>
   <script>
   for (let i = 0; i < 50; i++) {
     const a = document.createElement("a");
     a.download = "file-" + i + ".txt";
     a.href = URL.createObjectURL(new Blob(["file " + i + "\n"]));
     document.body.append(a);
     a.click();
   }
   </script>
   ```

2. Look in the Downloads folder.

**Expected:** the browser asks before saving more than the first file.

**Actual:** all 50 files are saved without asking. An embedder that tries to cancel them from the
download observer is too late: the files are already finished.

### Version

Ladybird master `c782d38f29d7` (2026-12-23), Linux. (First seen on `4cf925a8d40b`, 2026-12-16; the
download reworks of 2026-12-21 and 2026-12-23 didn't change it.)
