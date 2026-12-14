# Changelog

What changed in each release, newest first, in the form of [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/).
`platform/release.sh` publishes a version's section as its GitHub release notes, and stops when the version has
none: add it with the change. Releases before 0.3.4 have their notes on GitHub.

## [0.3.10] - 2026-12-14

### Fixed

- On phones, a sent message's paper plane no longer turns see-through, showing only its outline.

## [0.3.9] - 2026-12-09

### Added

- Saving an attachment, all of them as a .zip, or a message shows a toast naming the file, with Open, and the
  attachment's download button turns into a check for a moment.
- The mail Home shows (new, flagged, snoozed) is downloaded for reading offline in every folder, whatever "Keep mail
  offline" covers.

### Changed

- Home lists New first, then Coming up. Flagged mail is no longer a section of its own: the Flagged chip shows all of
  it.
- On phones, a saved file goes to the phone's Downloads, where Files and other apps find it, and a notification
  opens it.
- The sidebar's Calendar button is highlighted while the calendar is open, not all the time; collapsed, its icon is
  in the accent colour.

### Fixed

- On phones, the keyboard no longer covers what is typed in a new message: the page scrolls to the cursor, and the
  text keeps at least half of the room left.
- Typing on a phone's keyboard no longer makes the word being typed flicker.
- The mail list no longer stutters or jumps while mail downloads in the background.

## [0.3.8] - 2026-12-02

### Added

- jackdaw handles `mailto:` links, with the link's Cc, Bcc, subject and body. On Linux, `install.sh` makes it the
  desktop's mail handler, and a link opened while jackdaw runs goes to the running window. On Android, apps that send
  mail offer jackdaw.
- Emoji in subjects, names and mail are shown in colour instead of "?", as are characters of other scripts (Chinese,
  Japanese, Korean) from the system's fonts. On Android the system draws the emoji.

### Changed

- Zooming the reader keeps the place in the mail, without reloading it or sliding it in.

### Fixed

- A name with a comma (`"PSYONIC, Inc."`) picked from the address suggestions, or in a draft opened again, no longer
  splits into two broken addresses when the mail is sent.
- Opening or collapsing a folder while mail syncs no longer freezes jackdaw until the server answers.
- A new mail's notification shows its text when expanded, and tapping it opens the mail without a wait for it to
  download.
- Sender avatars use the letters of a name, not an emoji in it.
- Toolbar icons no longer disappear when hovered after a while.
- On phones, a tap on the reader's zoom menu no longer selects text in the mail under it.
- An attachment's download button no longer looks cut out of its chip when hovered.

## [0.3.7] - 2026-11-28

### Added

- Home: jackdaw opens on it, at the top of the sidebar. A line with the day's agenda, chips for quiet folders with new
  mail, then the mail in sections: Coming up (snoozed mail back within a day, scheduled sends), Flagged (the newest
  three, the rest a search away) and New (unread mail from every folder but Junk, Trash, Sent and Drafts). They are
  the list's own rows: the reading pane, the menu and the keys work on them.
- Folders can be left out of Home and its notifications, from a folder's menu or Settings > Sync (`[home] exclude`).
  Their unread count turns grey, and a dot marks mail that came in since the folder was last opened.
- New mail in other folders than the Inbox notifies too, at the next check of the folders.
- Undo send waits 0 to 10 seconds, 5 by default (Settings > Compose).

### Changed

- Snooze from a message's menu shows its times in the same menu, with a way back.

### Fixed

- Previews and subjects no longer show "?" for the invisible characters newsletters pad them with, nor for symbols
  such as Ⓘ, ✓ and ★. Ruled lines (`-----`) are left out of previews.
- Brightly coloured buttons in HTML mail stay readable in the dark theme.
- An underlined link no longer breaks between its words.

## [0.3.6] - 2026-11-27

### Added

- Search the server from the list: a button where nothing on this device matches, and a link after the count where
  something does, on Android too.
- A search word with punctuation (`gringotts.secoro`, `a@b.de`, `re-run`) matches only as typed, case aside. The
  server's matches for it are downloaded and checked, since mail servers split such words. Rules for new mail match
  such words the same way.
- Every folder can be kept offline: Settings > Sync chooses Inbox or All folders, and how far back (None, 30 days,
  90 days, 1 year or All); `[sync] prefetch_folders`, and `prefetch_days = -1` for all. Downloads show their progress.
- Web addresses written as text in HTML mail are links, also where the mail splits one over several styled pieces.
- Android: an expanded new-mail notification shows the opening of the message under its subject.
- A message's attachments, when they would take more than a row, fold into one chip with their count and size; a tap
  shows them.
- A conversation comes in as it opens: its subject, then each message on screen, one after another.

### Changed

- Long conversations open at once: a collapsed message is read only when it is opened.

### Fixed

- Underlined and struck-through text in HTML mail is underlined across the spaces too.
- HTML mail built of deeply nested tables (an order confirmation 13 deep took 10 s) opens at once: litehtml
  measured every table cell again at each level (`platform/patches/`).
- Prices with a raised currency sign and cents in HTML mail show them, where they were left out.

## [0.3.5] - 2026-11-25

### Added

- While `Ctrl` + wheel magnifies, a corner box shows the window in small with the magnified part marked; it moves to
  the other corner when the pointer is over it.

### Fixed

- The magnified view no longer shakes with the pointer still.
- Magnified text is sharp all the way through the zoom, without a jump into focus once it stops, and no letter moves
  as it zooms.
- The first magnification no longer stalls, and magnifying no longer keeps memory once it ends.

## [0.3.4] - 2026-11-24

### Added

- A search bar over every page (over the mail list on Android), opened with `/` or `Ctrl+K` from anywhere. As you
  type it lists mail, folders, settings, calendar events, people and actions; the arrows pick one and `Enter` opens
  it. With none picked, `Enter` searches the mail into the list as before. The search words are marked in the
  list's senders and subjects.
- Animations and effects, on by default and kept per device (Settings > Appearance, `[view] effects`):
  - a sent message folds into a paper plane that circles while Undo waits, then flies off; Undo brings it back
  - Send later closes the message into an envelope with a clock that flies to Drafts
  - a message deleted to the Trash burns away like paper, and the rows below then close up
  - dialogs, the keys help and the phone's folder drawer blur the page behind them; dialogs rise into place
  - new mail slides in at the top and glows, unread counts roll, a flag pops with a spark
  - an empty Inbox shows drifting clouds and a gliding plane; the phone's pull to refresh is a slingshot
  - pages slide and fade in, and list rows lift under the pointer
- Links in plain-text mail, bare or in `<...>`, are links.
- Message zoom for the session: out, in and 100% in the reader's toolbar, and `Ctrl+-` / `Ctrl+=` / `Ctrl+0`.
- `Ctrl` + wheel magnifies around the pointer until `Ctrl` is let go.
- Not junk, in the reader's toolbar and the list's menu in a Junk folder: back to the Inbox, where the rules run on
  the message.
- Rules can be edited in place (Settings > Rules, the pencil).

### Changed

- `Ctrl`+click opens a link (a tap on Android); a plain click selects text, as on any text.
- Buttons are raised, with a soft shadow and a lit edge; they rise on hover and ripple on a press. Switches slide.
- Dialogs are centred in the window, with a shadow.
- Move to shows the folders as a tree with the sidebar's arrows, by their readable names, and scrolls.
- Folders are in tree order everywhere: a special folder's subfolders (those of Archives) stay under it.
- Calendar in the sidebar is a full-width button.
- On Android, keyboard shortcuts no longer show in hints, placeholders or tooltips, and Keys is not in the sidebar.

### Fixed

- A key pressed and released within one frame counts: Esc and other quick taps needed several presses on some
  keyboards.
- Esc closes the keys help at once, and Keys in the sidebar opens it.
- Archive works on servers that mark no folder as the archive, when one is named Archives.
- On Android, a tap outside a dialog cancels it, and prompts have OK and Cancel.
- A tap on an Undo toast no longer opens the message under it.
- The Move to list showed only its first folders.
- A list row under the pointer at its edge no longer flickers.
