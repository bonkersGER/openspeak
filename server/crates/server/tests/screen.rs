//! Shared screens.

mod common;

use std::time::Duration;

use common::{Client, LOBBY, TALK, start_server};
use openspeak_protocol::{CAMERA, ClientMessage, ErrorCode, ServerMessage};

const MOMENT: Duration = Duration::from_millis(150);

async fn share(client: &mut Client, sharing: bool) {
    client.ws.send(&ClientMessage::SetSharing { sharing }).await;
    while next_sharing(client).await != (client.id, sharing) {}
}

async fn next_sharing(client: &mut Client) -> (u32, bool) {
    let sharing = |m| match m {
        ServerMessage::UserSharing { session_id, sharing } => Some((session_id, sharing)),
        ServerMessage::Error { message, .. } => panic!("{message}"),
        _ => None,
    };
    client.ws.recv_until(sharing).await
}

/// The way older clients ask, for one screen.
async fn watch(client: &mut Client, session_id: Option<u32>) {
    client.ws.send(&ClientMessage::Watch { session_id, session_ids: None, sound: false }).await;
}

async fn watch_all(client: &mut Client, session_ids: &[u32]) {
    let session_ids = Some(session_ids.to_vec());
    client.ws.send(&ClientMessage::Watch { session_id: None, session_ids, sound: false }).await;
}

async fn watch_with_sound(client: &mut Client, session_ids: &[u32]) {
    let session_ids = Some(session_ids.to_vec());
    client.ws.send(&ClientMessage::Watch { session_id: None, session_ids, sound: true }).await;
}

/// Plays one packet of the sharer's sound and returns what each of the others hears of it.
async fn play<const N: usize>(
    sharer: &mut Client,
    content: &[u8],
    listeners: [&mut Client; N],
) -> [Vec<(u32, Vec<u8>)>; N] {
    sharer.play_screen_sound(content);
    sharer.run_for(Duration::from_millis(20)).await;
    let mut result = [const { Vec::new() }; N];
    for (i, listener) in listeners.into_iter().enumerate() {
        listener.run_for(MOMENT).await;
        result[i] = std::mem::take(&mut listener.screen_heard);
        assert!(listener.heard.is_empty(), "taken for voice: {:?}", listener.heard);
    }
    result
}

async fn watchers(client: &mut Client) -> Vec<u32> {
    let watchers = |m| match m {
        ServerMessage::Watchers { session_ids, .. } => Some(session_ids),
        _ => None,
    };
    client.ws.recv_until(watchers).await
}

/// Who watches, and whether all of them can show H.264.
async fn watchers_h264(client: &mut Client) -> (Vec<u32>, bool) {
    let watchers = |m| match m {
        ServerMessage::Watchers { session_ids, h264, .. } => Some((session_ids, h264)),
        _ => None,
    };
    client.ws.recv_until(watchers).await
}

/// Shows one picture and returns what each of the others gets to see.
async fn show<const N: usize>(
    sharer: &mut Client,
    keyframe: bool,
    content: &[u8],
    viewers: [&mut Client; N],
) -> [Vec<(u32, u64, Vec<u8>)>; N] {
    sharer.show(keyframe, content);
    sharer.run_for(Duration::from_millis(20)).await;
    let mut result = [const { Vec::new() }; N];
    for (i, viewer) in viewers.into_iter().enumerate() {
        viewer.run_for(MOMENT).await;
        result[i] = std::mem::take(&mut viewer.seen);
    }
    sharer.run_for(Duration::from_millis(20)).await;
    result
}

#[tokio::test]
async fn screens_are_seen_by_those_who_want_to() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;

    // Pictures without having said so go nowhere, and nobody can ask for them.
    assert_eq!(show(&mut a, true, b"secret", [&mut b]).await, [vec![]]);
    watch(&mut b, Some(a.id)).await;
    assert_eq!(b.ws.error().await, ErrorCode::NotFound);
    let own = a.id;
    watch(&mut a, Some(own)).await;
    assert_eq!(a.ws.error().await, ErrorCode::NotFound);

    share(&mut a, true).await;
    assert_eq!(next_sharing(&mut b).await, (a.id, true));
    assert_eq!(show(&mut a, true, b"one", [&mut b, &mut c]).await, [vec![], vec![]]);

    // Whoever comes later begins with a complete picture, which the server asks for.
    watch(&mut b, Some(a.id)).await;
    assert_eq!(watchers(&mut a).await, [b.id]);
    a.run_for(MOMENT).await;
    assert_eq!(a.keyframes_wanted, 1);
    assert_eq!(show(&mut a, false, b"two", [&mut b, &mut c]).await, [vec![], vec![]]);
    let [b_seen, c_seen] = show(&mut a, true, b"three", [&mut b, &mut c]).await;
    assert_eq!((b_seen, c_seen), (vec![(a.id, 1, b"three".to_vec())], vec![]));
    let [b_seen] = show(&mut a, false, b"four", [&mut b]).await;
    assert_eq!(b_seen, [(a.id, 2, b"four".to_vec())]);

    // Two at once: everybody sees the one they have chosen.
    share(&mut c, true).await;
    watch(&mut a, Some(c.id)).await;
    assert_eq!(watchers(&mut c).await, [a.id]);
    let [a_seen, b_seen] = show(&mut c, true, b"other", [&mut a, &mut b]).await;
    assert_eq!((a_seen.len(), b_seen.len()), (1, 0));

    watch(&mut b, None).await;
    assert!(watchers(&mut a).await.is_empty());
    assert_eq!(show(&mut a, true, b"five", [&mut b]).await, [vec![]]);
}

#[tokio::test]
async fn several_screens_are_watched_at_once() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    share(&mut a, true).await;
    share(&mut b, true).await;

    // Each screen arrives in a section of its own, numbered on its own.
    watch_all(&mut c, &[a.id, b.id]).await;
    assert_eq!(watchers(&mut a).await, [c.id]);
    assert_eq!(watchers(&mut b).await, [c.id]);
    let [c_seen] = show(&mut a, true, b"red", [&mut c]).await;
    assert_eq!(c_seen, [(a.id, 1, b"red".to_vec())]);
    let [c_seen] = show(&mut b, true, b"blue", [&mut c]).await;
    assert_eq!(c_seen, [(b.id, 1, b"blue".to_vec())]);
    let [c_seen] = show(&mut a, false, b"red again", [&mut c]).await;
    assert_eq!(c_seen, [(a.id, 2, b"red again".to_vec())]);
    let views = std::mem::take(&mut c.seen_in);
    assert_eq!((views[0] == views[2], views[0] != views[1]), (true, true), "{views:?}");

    // Leaving one out keeps the other where it was.
    watch_all(&mut c, &[b.id]).await;
    assert!(watchers(&mut a).await.is_empty());
    assert_eq!(show(&mut a, true, b"red", [&mut c]).await, [vec![]]);
    let [c_seen] = show(&mut b, true, b"blue again", [&mut c]).await;
    assert_eq!(c_seen, [(b.id, 2, b"blue again".to_vec())]);
    assert_eq!(c.seen_in, [views[1]]);

    // More than a client may watch is refused, and so is anybody who is not sharing, while the
    // others are still watched.
    let too_many = vec![a.id; openspeak_protocol::MAX_WATCHED + 1];
    watch_all(&mut c, &too_many).await;
    assert_eq!(c.ws.error().await, ErrorCode::InvalidRequest);
    let own = c.id;
    watch_all(&mut c, &[a.id, own]).await;
    assert_eq!(c.ws.error().await, ErrorCode::NotFound);
    assert_eq!(watchers(&mut a).await, [c.id]);

    watch_all(&mut c, &[]).await;
    assert!(watchers(&mut a).await.is_empty());
}

#[tokio::test]
async fn screens_are_heard_by_those_who_want_to() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    let mut d = Client::connect(server, "d").await;

    // Nothing without sharing.
    assert_eq!(play(&mut a, b"early", [&mut b]).await, [vec![]]);

    // Only for those watching who asked for the sound; older clients do not.
    share(&mut a, true).await;
    watch_with_sound(&mut b, &[a.id]).await;
    assert_eq!(watchers(&mut a).await, [b.id]);
    watch_all(&mut c, &[a.id]).await;
    assert_eq!(watchers(&mut a).await, [b.id, c.id]);
    let sound = (a.id, b"music".to_vec());
    let heard = play(&mut a, b"music", [&mut b, &mut c, &mut d]).await;
    assert_eq!(heard, [vec![sound.clone()], vec![], vec![]]);

    // Voice still goes to everybody, as voice.
    a.speak(b"hello");
    a.run_for(Duration::from_millis(20)).await;
    b.run_for(MOMENT).await;
    assert_eq!(std::mem::take(&mut b.heard), [(a.id, b"hello".to_vec())]);
    assert!(b.screen_heard.is_empty());

    // Not while the sound is off, nor after watching has ended.
    b.set_state(false, true).await;
    assert_eq!(play(&mut a, b"music", [&mut b]).await, [vec![]]);
    b.set_state(false, false).await;
    assert_eq!(play(&mut a, b"music", [&mut b]).await, [vec![sound]]);
    watch_with_sound(&mut b, &[]).await;
    assert_eq!(watchers(&mut a).await, [c.id]);
    assert_eq!(play(&mut a, b"music", [&mut b]).await, [vec![]]);
}

#[tokio::test]
async fn the_sound_of_screens_takes_no_place_of_a_voice() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    let mut d = Client::connect(server, "d").await;
    // Both have places for 2 voices; the first also 4 for the sound of screens.
    let mut new = Client::connect(server, "new").await;
    let mut old = Client::connect_old(server, "old").await;

    share(&mut a, true).await;
    share(&mut b, true).await;
    for listener in [&mut new, &mut old] {
        watch_with_sound(listener, &[a.id, b.id]).await;
    }
    for sharer in [&mut a, &mut b] {
        while watchers(sharer).await != [new.id, old.id] {}
    }

    // Two play the sound of their screens while two others talk, which fills the places for
    // voices.
    for _ in 0..5 {
        for sharer in [&mut a, &mut b] {
            sharer.play_screen_sound(b"music");
            sharer.run_for(Duration::from_millis(10)).await;
        }
        for speaker in [&mut c, &mut d] {
            speaker.speak(b"hello");
            speaker.run_for(Duration::from_millis(10)).await;
        }
        new.run_for(MOMENT).await;
        old.run_for(MOMENT).await;
    }
    let sources = |heard: &[(u32, Vec<u8>)]| {
        let mut ids: Vec<_> = heard.iter().map(|(id, _)| *id).collect();
        ids.sort_unstable();
        ids.dedup();
        ids
    };
    assert_eq!(sources(&new.heard), [c.id, d.id]);
    assert_eq!(sources(&new.screen_heard), [a.id, b.id]);
    assert_eq!(new.screen_heard_apart, new.screen_heard.len());
    // An older client hears what fits in its places, as before.
    assert_eq!(sources(&old.heard).len() + sources(&old.screen_heard).len(), 2);
    assert_eq!(old.screen_heard_apart, 0);
}

#[tokio::test]
async fn screens_stay_in_the_channel_they_were_shared_in() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    share(&mut a, true).await;
    watch(&mut b, Some(a.id)).await;
    assert_eq!(watchers(&mut a).await, [b.id]);
    assert_eq!(show(&mut a, true, b"one", [&mut b]).await[0].len(), 1);

    // A viewer who goes sees nothing more, and has to choose again after coming back.
    b.join(TALK).await;
    assert!(watchers(&mut a).await.is_empty());
    assert_eq!(show(&mut a, true, b"two", [&mut b]).await, [vec![]]);
    watch(&mut b, Some(a.id)).await;
    assert_eq!(b.ws.error().await, ErrorCode::NotFound);
    b.join(LOBBY).await;
    assert_eq!(show(&mut a, true, b"three", [&mut b]).await, [vec![]]);

    // Going elsewhere ends sharing, wherever the viewers are.
    watch(&mut b, Some(a.id)).await;
    assert_eq!(watchers(&mut a).await, [b.id]);
    a.ws.send(&ClientMessage::join(TALK)).await;
    assert_eq!(next_sharing(&mut a).await, (a.id, false));
    b.join(TALK).await;
    assert_eq!(show(&mut a, true, b"four", [&mut b]).await, [vec![]]);

    // Somebody who vanishes leaves nobody watching.
    share(&mut a, true).await;
    watch(&mut b, Some(a.id)).await;
    assert_eq!(watchers(&mut a).await, [b.id]);
    b.ws.send(&ClientMessage::join(TALK)).await;
    drop(b);
    assert!(watchers(&mut a).await.is_empty());
}

#[tokio::test]
async fn bandwidth_is_limited() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    share(&mut a, true).await;
    watch(&mut b, Some(a.id)).await;
    assert_eq!(watchers(&mut a).await, [b.id]);

    // 1000 kbit/s: 375 kB may come at once. Voice is not affected.
    let content = [7; 1100];
    let start = std::time::Instant::now();
    for n in 0..500 {
        a.show(n == 0, &content);
        // Often enough that what reaches the receiver fits in its socket's buffer.
        if n % 5 == 4 {
            a.run_for(Duration::from_millis(1)).await;
            b.run_for(Duration::from_millis(1)).await;
        }
    }
    b.run_for(MOMENT).await;
    // Short sleeps can take 15 ms on Windows, and the allowance refills
    // meanwhile: 125 kB/s, about 114 of these pictures.
    let refilled = (start.elapsed().as_secs_f64() * 114.0) as usize;
    let seen = b.seen.len();
    assert!((300..400 + refilled).contains(&seen), "{seen} (+{refilled})");
    a.speak(b"hello");
    a.run_for(Duration::from_millis(20)).await;
    b.run_for(MOMENT).await;
    assert_eq!(b.heard, [(a.id, b"hello".to_vec())]);
}

#[tokio::test]
async fn screens_go_in_h264_while_all_who_watch_can_show_it() {
    let server = start_server(None).await;
    let mut a = Client::connect_h264(server, "a").await;
    let mut b = Client::connect_h264(server, "b").await;
    let mut c = Client::connect(server, "c").await;

    share(&mut a, true).await;
    watch(&mut b, Some(a.id)).await;
    assert_eq!(watchers_h264(&mut a).await, (vec![b.id], true));

    // A keyframe begins with the sequence parameter set; it reaches the one who watches
    // as it was sent, and pictures after it follow.
    let sps = [0x67, 0x64, 0x00, 0x33, 0xac];
    let slice = [0x41, 0x9a, 0x02];
    for nal in [&sps[..], &slice[..]] {
        a.show_h264(nal);
        a.run_for(Duration::from_millis(20)).await;
    }
    b.run_for(MOMENT).await;
    c.run_for(MOMENT).await;
    let seen: Vec<_> = b.seen_h264.drain(..).map(|(id, _, data)| (id, data)).collect();
    assert_eq!(seen, [(a.id, sps.to_vec()), (a.id, slice.to_vec())]);
    assert!(c.seen_h264.is_empty());

    // One who cannot show it makes the sharer turn back to VP9, until they go.
    watch(&mut c, Some(a.id)).await;
    assert!(!watchers_h264(&mut a).await.1);
    watch(&mut c, None).await;
    assert_eq!(watchers_h264(&mut a).await, (vec![b.id], true));

    // Without H.264 a later viewer begins only with a keyframe, which an SPS starts.
    watch(&mut b, None).await;
    assert_eq!(watchers_h264(&mut a).await, (vec![], true));
    watch(&mut b, Some(a.id)).await;
    watchers_h264(&mut a).await;
    a.show_h264(&slice);
    a.run_for(Duration::from_millis(20)).await;
    b.run_for(MOMENT).await;
    assert!(b.seen_h264.is_empty(), "a picture without its keyframe went through");
    a.show_h264(&sps);
    a.run_for(Duration::from_millis(20)).await;
    b.run_for(MOMENT).await;
    assert_eq!(b.seen_h264.len(), 1);
}

async fn camera(client: &mut Client, camera: bool) {
    client.ws.send(&ClientMessage::SetCamera { camera }).await;
    while next_camera(client).await != (client.id, camera) {}
}

async fn next_camera(client: &mut Client) -> (u32, bool) {
    let camera = |m| match m {
        ServerMessage::UserCamera { session_id, camera } => Some((session_id, camera)),
        ServerMessage::Error { message, .. } => panic!("{message}"),
        _ => None,
    };
    client.ws.recv_until(camera).await
}

/// Who watches the screen, and who the webcam.
async fn all_watchers(client: &mut Client) -> (Vec<u32>, Vec<u32>) {
    let watchers = |m| match m {
        ServerMessage::Watchers { session_ids, camera_ids, .. } => Some((session_ids, camera_ids)),
        _ => None,
    };
    client.ws.recv_until(watchers).await
}

/// Shows one picture of the webcam and returns what each of the others gets to see.
async fn show_camera<const N: usize>(
    sharer: &mut Client,
    keyframe: bool,
    content: &[u8],
    viewers: [&mut Client; N],
) -> [Vec<(u32, u64, Vec<u8>)>; N] {
    sharer.show_camera(keyframe, content);
    sharer.run_for(Duration::from_millis(20)).await;
    let mut result = [const { Vec::new() }; N];
    for (i, viewer) in viewers.into_iter().enumerate() {
        viewer.run_for(MOMENT).await;
        result[i] = std::mem::take(&mut viewer.seen);
    }
    sharer.run_for(Duration::from_millis(20)).await;
    result
}

#[tokio::test]
async fn webcams_are_seen_apart_from_screens() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    let face = a.id | CAMERA;

    // Not before it is on.
    watch_all(&mut b, &[face]).await;
    assert_eq!(b.ws.error().await, ErrorCode::NotFound);
    camera(&mut a, true).await;
    assert_eq!(next_camera(&mut b).await, (a.id, true));
    assert_eq!(show_camera(&mut a, true, b"hidden", [&mut b]).await, [vec![]]);

    // Watched, it goes only to who wants it, as the webcam and not as the screen.
    watch_all(&mut b, &[face]).await;
    assert_eq!(all_watchers(&mut a).await, (vec![], vec![b.id]));
    a.run_for(MOMENT).await;
    assert_eq!((a.camera_keyframes_wanted, a.keyframes_wanted), (1, 0));
    let [b_seen, c_seen] = show_camera(&mut a, true, b"face", [&mut b, &mut c]).await;
    assert_eq!((b_seen, c_seen), (vec![(face, 1, b"face".to_vec())], vec![]));

    // Screen and webcam at once, each in a stream of its own.
    share(&mut a, true).await;
    watch_all(&mut b, &[a.id, face]).await;
    assert_eq!(all_watchers(&mut a).await, (vec![b.id], vec![b.id]));
    let [screen] = show(&mut a, true, b"desk", [&mut b]).await;
    assert_eq!(screen.iter().map(|s| s.0).collect::<Vec<_>>(), [a.id]);
    let streams_before = b.seen_in.clone();
    let [webcam] = show_camera(&mut a, false, b"smile", [&mut b]).await;
    assert_eq!(
        webcam.iter().map(|s| (s.0, s.2.clone())).collect::<Vec<_>>(),
        [(face, b"smile".to_vec())]
    );
    assert_ne!(b.seen_in.last(), streams_before.last(), "another stream than the screen");

    // Going elsewhere turns it off, for those who stayed as well.
    a.join(TALK).await;
    assert_eq!(next_camera(&mut b).await, (a.id, false));
    assert_eq!(show_camera(&mut a, true, b"gone", [&mut b]).await, [vec![]]);
}

#[tokio::test]
async fn more_webcams_than_screens_can_be_watched() {
    let server = start_server(None).await;
    let mut viewer = Client::connect(server, "viewer").await;
    let mut others = Vec::new();
    for i in 0..6 {
        let mut other = Client::connect(server, &format!("cam{i}")).await;
        camera(&mut other, true).await;
        share(&mut other, true).await;
        others.push(other);
    }
    // Six webcams: more than four screens, fewer than all views.
    let faces: Vec<_> = others.iter().map(|o| o.id | CAMERA).collect();
    watch_all(&mut viewer, &faces).await;
    for other in &mut others {
        assert_eq!(all_watchers(other).await.1, [viewer.id]);
    }
    for other in &mut others {
        other.show_camera(true, b"hi");
        other.run_for(Duration::from_millis(20)).await;
    }
    viewer.run_for(MOMENT * 2).await;
    let mut seen: Vec<_> = viewer.seen.iter().map(|s| s.0).collect();
    seen.sort_unstable();
    assert_eq!(seen, faces);
    let mut streams = viewer.seen_in.clone();
    streams.sort_unstable();
    streams.dedup();
    assert_eq!(streams.len(), 6);

    // Five screens are still too many.
    let screens: Vec<_> = others.iter().take(5).map(|o| o.id).collect();
    watch_all(&mut viewer, &screens).await;
    assert_eq!(viewer.ws.error().await, ErrorCode::InvalidRequest);
}
