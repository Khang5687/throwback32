# Asphalt 8: play the other tracks

Asphalt 8 version 3.9.0 downloads only Nevada, Iceland and Tokyo today. Its
server no longer gives out the other tracks. If you still have their files, for
example in a backup of an old phone, the game can use them.

We do not share or link the files. This page tells you which ones they are and
where they go.

## What plays

Tried on a OnePlus 13 in quick races, with **Play offline** on. We drove a part
of each race, not to the finish.

- **Good:** Venice, Sector 8, Azure Coast, Barcelona, London, French Guiana,
  Mount Teide, the Alps, the Great Wall.
- **Plays with a fault:** San Diego Harbor. Part of the sky is a dark panel.
- **Not tried:** Bermuda, Rio, Patagonia, Subway.
- **Does not play:** Dubai. It closed the game while loading, both times.

## What you need

- Asphalt 8 version 3.9.0 in Throwback32, started once, with its own files
  downloaded.
- The track files, from version 2.9.0 of the game. The table below has their
  names and checksums. You don't need all of them.
- A computer with Python 3.8 or newer.

## Steps

1. Put your track files in one folder on the computer, say `dlcs`. Work with
   copies: step 3 changes two of them.
2. Close the game. Copy its `files` folder from the phone to the computer. It is
   `armbat/Android/data/com.gameloft.android.ANMP.GloftA8HM/files`. If you added
   the game before app 0.1.9, it is `external/files` in the same place.
3. Run [`tools/asphalt8_tracks.py`](../tools/asphalt8_tracks.py):

   ```sh
   python3 asphalt8_tracks.py dlcs files
   ```

   It writes `mnhtn_metadata_android`, the game's list of installed tracks.
   Without that list the game says "No Internet connection available". The Alps
   and the Great Wall also get a colour table that their files lack. Without it
   their picture is black. If the script finds no table in your `files` folder,
   it leaves those two out.
4. Copy the track files and `mnhtn_metadata_android` from `dlcs` into the `dlcs`
   folder inside the game's `files` folder on the phone. Make that folder if it
   is not there.
5. Start the game with **Play offline** on, open **Quick Race** and swipe to the
   track.

Something wrong? Delete `mnhtn_metadata_android` on the phone. The game then
has its own three tracks again, and your save stays as it is.

With the root module, the folder is
`Android/data/com.gameloft.android.ANMP.GloftA8HM/files/dlcs`. We have not tried
that.

## The files

| Track | File | Bytes | sha256 |
|---|---|---|---|
| Venice | `dlc_v2_etc2_track_ven_android_ven_15.jpk` | 62,556,152 | `5f046dca5d0acb14c0c17779a2cfbdd4a43fe5383a89827496d50ce6cf306642` |
| Sector 8 | `dlc_v2_etc2_track_arx_android_arx_17.jpk` | 64,828,686 | `56e9372aa37d212a8e58555e16f0cd714db5f18887eda2fa7b50a5aaf24e85af` |
| Azure Coast (Monaco) | `dlc_v2_etc2_track_mon_android_mon_15.jpk` | 28,693,608 | `d3d6ad714c534d7d5a7da2f25adea2cd20e352ce1c39a7ad96605326d0c89707` |
| Barcelona | `dlc_v2_etc2_track_bar_android_bar_17.jpk` | 47,622,149 | `da512e697c9540897bd03a20cdc5e775e584aaa39c0a8fbebe195d2116ec6ff2` |
| London | `dlc_v2_etc2_track_ldn_android_ldn_16.jpk` | 53,832,940 | `17499782c0dfeaa8b341087b814bb36a0ba31ebe2edbe8cd48a2e6cef6c1b9a2` |
| French Guiana | `dlc_v2_etc2_track_guy_android_guy_18.jpk` | 48,276,939 | `fc726f0cf19089525950aa2738f7f0e237c6f0854b16137144d4d23129f1ed4d` |
| Mount Teide (Tenerife) | `dlc_v2_etc2_track_ten_android_ten_15.jpk` | 75,817,275 | `7bce52d16adacf7fffaaa4817b05ba00217dd7c8af36d4c3cd0f6adc73ac17c2` |
| The Alps | `dlc_v2_etc2_track_alp_android_alp_18.jpk` | 24,809,221 | `b529c2be3a6891d7e4961466680795d0a77cd0696e70a7b8f296959f8ad5b393` |
| The Great Wall | `dlc_v2_etc2_track_chn_android_chn_17.jpk` | 81,965,658 | `1dffed46eb4bf8de02652a5755cf9c3d633a9d43f6ad8be153bcb046bc04581e` |
| San Diego Harbor | `dlc_v2_etc2_track_san_android_san_15.jpk` | 55,361,232 | `a19d33216b9fa0e31c7d4931e11b816ac75f156ae1e148159fd881dce0f7cadb` |
| Bermuda | `dlc_v2_etc2_track_ber_android_ber_17.jpk` | 39,407,326 | `f0fb3e3f2d1ca0fd0bcec53033f05ab9bcdde0710cc3327a607431470678c0ac` |
| Rio | `dlc_v2_etc2_track_rio_android_rio_15.jpk` | 63,308,477 | `85c3e187b3c277d14c6b37a5988421466822bc08cb701442ad832b5404009878` |
| Patagonia | `dlc_v2_etc2_track_pat_android_pat_16.jpk` | 75,293,510 | `0ce71d8fd092afc43864cb113ef48a052bf854c8928c377839f70558cf0a3658` |
| Subway | `dlc_v2_etc2_track_sub_android_sub_17.jpk` | 33,513,909 | `c75369b1ae1821facd746cf86ba2912705990069aff930071e4980f345051bc7` |
| Dubai | `dlc_v2_etc2_track_dub_android_dub_17.jpk` | 57,312,277 | `20e25c7421a657e98c966d5241e2125eb5788fa83ceb5cd36140e74ff0ebdffe` |
