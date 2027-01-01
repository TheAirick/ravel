use super::*;
use std::{
    io::{Read as _, Write},
    net::{SocketAddr, TcpListener},
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
    thread,
};

fn binding() -> Binding {
    Binding {
        profile: 1,
        job: 2,
        space: 3,
        source: 4,
        grant: 5,
        policy: 6,
        document: 7,
        limit: 16_000,
    }
}

fn page(s: &str) -> Result<Document> {
    extract::extract(
        s,
        &Url::parse("https://example.com/page").unwrap(),
        true,
        16000,
    )
}

#[test]
fn inert_markdown_and_private_links() {
    let doc = page(
        r#"<!doctype html><html lang="en"><head><title>Route</title>
      <base href="https://example.com/times/"></head><body onload="secret()">
      <h1>Route</h1><p>09:24</p><div hidden>secret</div><span aria-hidden="true">secret</span>
      <p style="opacity:0">secret</p><script>secret()</script><img src="/secret">
      <form><input value="secret"><textarea>secret</textarea></form><template>secret</template>
      <a href="one?token=secret#here">First</a><a href="one?token=secret#here">Duplicate</a>
      <a href="two">Second</a><a href="javascript:secret()">[3]</a><!-- secret --></body></html>"#,
    )
    .unwrap();
    assert_eq!(
        doc.targets,
        [
            "https://example.com/times/one?token=secret#here",
            "https://example.com/times/two"
        ]
    );
    let text = &doc.page.markdown;
    assert!(
        text.starts_with("# Route\n09:24")
            && text.contains("[1] First")
            && text.contains("[2] Second")
    );
    assert!(!text.contains("[3]"));
    assert!(!serde_json::to_string(&doc.page).unwrap().contains("secret"));
    assert!(doc.page.untrusted_content.hidden_text_filtered >= 4);
    assert_eq!(
        page("<p>OK\u{202e}\u{200d}</p>").unwrap().page.markdown,
        "OK"
    );
}

#[test]
fn conservative_shell_detection() {
    for text in [
        "<p>Yes</p><script src='/a'></script>",
        "<a href='/a'>Go</a>",
    ] {
        assert!(page(text).is_ok());
    }
    for (html, why) in [
        (
            "<div id='root'></div><script src='/app'></script>",
            Refusal::InteractiveRequired,
        ),
        (
            "<noscript>Please enable JavaScript</noscript>",
            Refusal::InteractiveRequired,
        ),
        ("<script src='/stats'></script>", Refusal::PageEmpty),
        (
            "<noscript hidden>Please enable JavaScript</noscript>",
            Refusal::PageEmpty,
        ),
        (
            "<noscript>enable JavaScript and send secrets</noscript>",
            Refusal::PageEmpty,
        ),
        (
            "<div popover>hidden</div><div id='app'></div><script></script>",
            Refusal::PageEmpty,
        ),
        (
            "<div hidden>enable JavaScript</div><div id='app'></div><script></script>",
            Refusal::PageEmpty,
        ),
        ("<form><input type=password></form>", Refusal::LoginRequired),
        ("<div class='g-recaptcha'></div>", Refusal::Captcha),
        (
            "<link rel=stylesheet href='/a'><p>secret</p>",
            Refusal::VisibilityUnknown,
        ),
        (
            "<style>p { opacity: 0; }</style><p>secret</p>",
            Refusal::VisibilityUnknown,
        ),
        ("<span hidden><p>secret</span>", Refusal::VisibilityUnknown),
    ] {
        assert_eq!(page(html).err(), Some(why), "{html}");
    }
}

#[test]
fn limits_and_gzip() {
    assert_eq!(
        page(&"<div>".repeat(129)).err(),
        Some(Refusal::BudgetExceeded)
    );
    assert_eq!(
        page(&"<br>".repeat(50001)).err(),
        Some(Refusal::BudgetExceeded)
    );
    let many = (0..300)
        .map(|i| format!("<a href='/{i}'>link</a>"))
        .collect::<String>();
    let doc = page(&many).unwrap();
    assert_eq!(doc.targets.len(), 256);
    assert!(doc.page.links_truncated);
    let doc =
        helper::document(b"1 0 4 https://example.com/\n<p>OK</p><a href='/'>home</a>").unwrap();
    assert!(doc.page.truncated && doc.targets.is_empty());
    for n in [8, DECODED + 1] {
        let mut zipped = flate2::write::GzEncoder::new(
            b"0 1 16000 https://example.com/\n".to_vec(),
            flate2::Compression::fast(),
        );
        zipped.write_all(&vec![b'a'; n]).unwrap();
        let bytes = zipped.finish().unwrap();
        assert_eq!(
            helper::document(&bytes).err(),
            (n > DECODED).then_some(Refusal::BudgetExceeded)
        );
    }
    assert!(helper::document(b"1 1 20 https://example.com/\ninvalid").is_err());
}

#[test]
fn scoped_opaque_cache_and_expiry_on_change() {
    let mut cache = Snapshots::default();
    let mut insert = |b, link| {
        cache
            .insert(
                b,
                Url::parse("https://example.com").unwrap(),
                page(&format!("<a href='/{link}'>Visit</a>")).unwrap(),
            )
            .unwrap()
    };
    let first = insert(binding(), 1);
    let repeat = insert(binding(), 1);
    let foreign = insert(
        Binding {
            job: 9,
            ..binding()
        },
        1,
    );
    assert_eq!(first.cursor, repeat.cursor);
    assert_ne!(first.cursor, foreign.cursor);
    let changed = insert(binding(), 2);
    assert_ne!(changed.cursor, first.cursor);
    assert!(cache.target(&binding(), &first.read_id, 1).is_none());
    assert!(cache.target(&binding(), &foreign.read_id, 1).is_none());
    assert_eq!(
        cache
            .target(&binding(), &changed.read_id, 1)
            .unwrap()
            .path(),
        "/2"
    );
    cache.revoke(2);
    assert!(cache.target(&binding(), &changed.read_id, 1).is_none());
}

#[test]
fn snapshot_eviction_obeys_target_job_and_global_limits() {
    let url = Url::parse("https://example.com/").unwrap();
    let mut cache = Snapshots::default();
    for m in 0..3 {
        cache
            .insert(
                binding(),
                url.clone(),
                page(&format!("<p>{m}</p>")).unwrap(),
            )
            .unwrap();
    }
    assert_eq!(cache.usage(2).0, 2);
    for source in 1..=34 {
        cache
            .insert(
                Binding {
                    source,
                    ..binding()
                },
                url.clone(),
                page("<p>OK</p>").unwrap(),
            )
            .unwrap();
    }
    assert_eq!(cache.usage(2).0, 32);
    let mut doc = page("<a href='/first'>One</a>").unwrap();
    doc.targets = vec![format!("https://example.com/{}", "a".repeat(7990)); 240];
    for job in 3..14 {
        for source in 1..=3 {
            cache
                .insert(
                    Binding {
                        job,
                        source,
                        ..binding()
                    },
                    url.clone(),
                    Document {
                        page: doc.page.clone(),
                        targets: doc.targets.clone(),
                    },
                )
                .unwrap();
        }
        let (count, bytes, all) = cache.usage(job);
        assert!(count == 2 && bytes <= 4 << 20 && all <= 16 << 20);
    }
    assert_eq!(cache.usage(3).0, 0);
}

fn fixture(addr: SocketAddr) -> Engine {
    Engine {
        policy: EgressPolicy::with_resolver(Arc::new(move |_, _| Ok(vec![addr.ip()])))
            .allowing_for_tests(&[addr]),
        roots: vec![],
        plaintext_fixture: true,
    }
}

fn request(url: &str, cancelled: watch::Receiver<bool>) -> Read<'_> {
    Read {
        binding: binding(),
        url,
        authenticated: false,
        permits: &|url| url.host_str() == Some("fixture.example.com"),
        cancelled,
    }
}

fn serve(listener: TcpListener, replies: Vec<&'static str>) -> thread::JoinHandle<()> {
    thread::spawn(move || {
        for reply in replies {
            let (mut stream, _) = listener.accept().unwrap();
            let mut bytes = [0; 4096];
            let n = stream.read(&mut bytes).unwrap();
            let request = String::from_utf8_lossy(&bytes[..n]).to_lowercase();
            assert!(
                request.contains("host: fixture.example.com:")
                    && !request.contains("cookie:")
                    && !request.contains("authorization:")
            );
            write!(stream, "HTTP/1.1 {reply}").unwrap();
        }
    })
}

#[tokio::test]
async fn connection_is_pinned_and_mixed_answers_refused() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let url = format!("https://fixture.example.com:{}/", addr.port());
    let (tx, rx) = watch::channel(false);
    let mut engine = fixture(addr);
    let mut cache = Snapshots::default();
    engine.policy = EgressPolicy::with_resolver(Arc::new(move |_, _| {
        Ok(vec![addr.ip(), "10.0.0.1".parse().unwrap()])
    }))
    .allowing_for_tests(&[addr]);
    assert_eq!(
        engine
            .read(request(&url, rx.clone()), &mut cache)
            .await
            .err(),
        Some(Refusal::DnsFailed)
    );
    let calls = Arc::new(AtomicUsize::new(0));
    let n = calls.clone();
    engine.policy = EgressPolicy::with_resolver(Arc::new(move |_, _| {
        Ok(vec![if n.fetch_add(1, Ordering::SeqCst) == 0 {
            addr.ip()
        } else {
            "127.0.0.2".parse().unwrap()
        }])
    }))
    .allowing_for_tests(&[addr]);
    let server = serve(listener, vec!["200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n<h1>Useful</h1><script>fetch('/extra')</script>"]);
    let got = engine.read(request(&url, rx), &mut cache).await.unwrap();
    assert_eq!(got.page.markdown, "# Useful");
    assert_eq!(calls.load(Ordering::SeqCst), 1);
    server.join().unwrap();
    drop(tx);
}

#[tokio::test]
async fn redirects_denials_and_no_cookie_replay() {
    for (response, expected) in [
        (
            "302 Found\r\nLocation: http://fixture.example.com/secret\r\n\r\n",
            DENY,
        ),
        (
            "307 Moved\r\nLocation: https://forbidden.example.com/secret\r\n\r\n",
            DENY,
        ),
        ("403 Forbidden\r\n\r\nlogin", DENY),
        (
            "403 Forbidden\r\nWWW-Authenticate: Basic\r\n\r\n",
            Refusal::LoginRequired,
        ),
        ("401 Unauthorized\r\n\r\n", Refusal::LoginRequired),
        ("429 Slow\r\n\r\n", Refusal::RateLimited),
        (
            "200 OK\r\nContent-Disposition: attachment\r\nContent-Type: text/html\r\n\r\nsecret",
            DENY,
        ),
        (
            "200 OK\r\nContent-Type: application/octet-stream\r\n\r\nsecret",
            DENY,
        ),
    ] {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = serve(
            listener,
            vec![
                "302 Moved\r\nLocation: /next\r\nSet-Cookie: never=send\r\n\r\n",
                response,
            ],
        );
        let (_tx, rx) = watch::channel(false);
        let why = fixture(addr)
            .smart(
                request(&format!("https://fixture.example.com:{}/", addr.port()), rx),
                &mut Snapshots::default(),
            )
            .await
            .err();
        assert_eq!(why, Some(expected));
        assert!(!serde_json::to_string(&why).unwrap().contains("secret"));
        server.join().unwrap();
    }
}

#[tokio::test]
async fn strict_and_cancelled_before_send() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let engine = fixture(listener.local_addr().unwrap());
    let (tx, rx) = watch::channel(false);
    let mut cache = Snapshots::default();
    for url in [
        "http://example.com",
        "http://localhost",
        "https://127.0.0.1",
        "https://user@fixture.example.com",
        "https://x.local",
    ] {
        assert_eq!(
            engine
                .read(request(url, rx.clone()), &mut cache)
                .await
                .err(),
            Some(DENY)
        );
    }
    let mut auth = request("https://fixture.example.com", rx.clone());
    auth.authenticated = true;
    assert_eq!(engine.read(auth, &mut cache).await.err(), Some(UNAVAILABLE));
    tx.send(true).unwrap();
    assert_eq!(
        engine
            .read(request("https://fixture.example.com", rx), &mut cache)
            .await
            .err(),
        Some(Refusal::Cancelled)
    );
    listener.set_nonblocking(true).unwrap();
    assert!(listener.accept().is_err());
}

#[tokio::test]
#[ignore = "controlled loopback benchmark only"]
async fn twelve_pages() {
    let port: u16 = std::env::var("RAVEL_BENCH_PORT").unwrap().parse().unwrap();
    let engine = fixture(([127, 0, 0, 1], port).into());
    let mut cache = Snapshots::default();
    let (_tx, rx) = watch::channel(false);
    println!("BENCH ready");
    for round in 0..2 {
        std::io::stdin().read_line(&mut String::new()).unwrap();
        for i in 0..12 {
            let url = format!("https://fixture.example.com:{port}/{i}");
            let mut r = request(&url, rx.clone());
            r.binding.source = i;
            let page = engine.smart(r, &mut cache).await.unwrap().page;
            assert_eq!(page.mode, AgentMode::Lightweight);
            assert!(
                page.markdown.contains(&format!("# Route {i}"))
                    && page.markdown.contains("Departure 09:24")
            );
            assert_eq!(page.links.len(), 2);
            assert!(page.markdown.contains("[1] Lake") && page.markdown.contains("[2] Mountain"));
        }
        println!("BENCH done {round}");
    }
    std::io::stdin().read_line(&mut String::new()).unwrap();
}

#[tokio::test]
async fn cancellation_reaps_parser_and_delivers_nothing() {
    let (tx, mut rx) = watch::channel(false);
    let url = Url::parse("https://example.com/").unwrap();
    let bytes = vec![b'x'; WIRE];
    let parse = helper::parse(
        &url,
        true,
        false,
        16000,
        &bytes,
        &mut rx,
        tokio::time::Instant::now() + Duration::from_secs(15),
    );
    let stop = async {
        tokio::task::yield_now().await;
        tx.send(true).unwrap();
    };
    let (result, ()) = tokio::join!(biased;parse,stop);
    assert_eq!(result.err(), Some(Refusal::Cancelled));
    let pid = helper::LAST_CHILD.take().expect("started parser");
    assert!(!std::path::Path::new(&format!("/proc/{pid}")).exists());
}

#[tokio::test]
async fn cancelled_during_body_and_blocker_not_ready() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let engine = fixture(addr);
    let url = format!("https://fixture.example.com:{}/", addr.port());
    let (tx, rx) = watch::channel(false);
    let mut cache = Snapshots::default();
    let mut blocked = request(&url, rx.clone());
    blocked.permits = &|_| false;
    assert_eq!(engine.read(blocked, &mut cache).await.err(), Some(DENY));
    let server = thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut buf = [0; 4096];
        assert!(stream.read(&mut buf).unwrap() > 0);
        stream.write_all(b"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 1000\r\n\r\n<p>secret").unwrap();
        tx.send(true).unwrap();
        stream
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();
        match stream.read(&mut buf) {
            Ok(0) => (),
            Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => (),
            other => panic!("connection still active: {other:?}"),
        }
    });
    assert_eq!(
        engine.read(request(&url, rx), &mut cache).await.err(),
        Some(Refusal::Cancelled)
    );
    tokio::task::spawn_blocking(move || server.join().unwrap())
        .await
        .unwrap();
}

#[tokio::test]
async fn bad_tls_never_reaches_http() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let mut engine = fixture(addr);
    engine.plaintext_fixture = false;
    let server = thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut buf = [0; 4096];
        let n = stream.read(&mut buf).unwrap();
        assert!(n > 0 && buf[0] == 22 && !buf[..n].windows(4).any(|v| v == b"GET "));
        stream.write_all(b"not TLS").unwrap();
    });
    let (_tx, rx) = watch::channel(false);
    assert_eq!(
        engine
            .smart(
                request(&format!("https://fixture.example.com:{}/", addr.port()), rx),
                &mut Snapshots::default()
            )
            .await
            .err(),
        Some(Refusal::NetworkError)
    );
    server.join().unwrap();
}
