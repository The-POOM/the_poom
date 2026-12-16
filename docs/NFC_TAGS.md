# NFC tag list and favourites

NFC > EMULATE > SD now opens saved tags in the same list as USE AMIIBO,
with folders, page jumps and search.

## Saved tags

- The list shows `nfc` on the SD card and any folders inside it, so tags
  can be sorted into folders (for example `nfc/Work`, `nfc/Home`).
  `MyAmiibo` shows up here as a folder too.
- If `nfc_dumps` exists on the SD card, it shows as a folder at the top.
- UP and DOWN move one row. LEFT and RIGHT jump a whole screen.
- A opens a folder or starts emulating the selected tag. Full page dumps
  (NTAG and Ultralight) emulate the whole tag; other tags emulate their
  card ID, as before.
- B goes up one folder. In `nfc` itself, B goes back to the EMULATE menu.
- The Search row at the top finds tags by name in `nfc`, its folders and
  `nfc_dumps`.
- If the list can't be set up (not enough memory), the old flat list of
  `nfc_dumps` is shown instead.

## Favourites

Favourites work in the tag list and in USE AMIIBO.

- Hold A for 1.5 seconds on a tag or Amiibo to star it. Hold A again to
  unstar it. Starred entries start with `*`.
- When anything is starred, a `*Favourites` row shows under Search at the
  top level. It lists starred entries in the order they were starred.
- A favourite whose file was moved or deleted starts with `!` and shows
  "File missing" when opened. Hold A to unstar it.
- Up to 48 favourites.
- Favourites are kept in `poom/nfc_favourites.txt` on the SD card, one
  path per line. Deleting the file clears them; the tags themselves are
  never changed.
