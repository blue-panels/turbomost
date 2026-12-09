# The demo recording

The pictures at the top of the README, `assets/overview.gif` and
`assets/picture.png` in the [wiki](https://github.com/blue-panels/turbomost/wiki),
are made by `record.py` from this tree, on made-up data. They live in the wiki,
which is a repository of its own, so that the code does not carry them:

```sh
git clone https://github.com/blue-panels/turbomost.wiki.git
maint/demo/record.py turbomost.wiki/assets/overview.gif
maint/demo/record.py --screenshot turbomost.wiki/assets/picture.png
cd turbomost.wiki && git add assets && git commit -m "Record the demo again" && git push
```

- `fake_mattermost.py` is a Mattermost server with invented people, channels and
  messages on two sites, `acme.localhost` and `oss.localhost`. Nothing in the
  recording comes from a real server or from your settings.
- `redirect.c` is preloaded into turbomost and sends its connections to
  `*.localhost:443` to the port of the fake server, so that the addresses look
  real without root.
- turbomost is built in a temporary directory, with the check of the
  certificate turned off in that copy alone: the fake server's certificate is
  self-signed.
- The GIF is drawn from a terminal emulated by pyte, frame by frame, with the
  colors of kitty and DejaVu Sans Mono. pyte cannot draw pictures, so
  `--screenshot` runs turbomost in a real window of kitty, where `drive.py`
  types the keys, and takes a picture of the window. The window shows on the
  screen for about fifteen seconds.

Needed: Python 3 with pyte and Pillow, kitty, xprop, PyGObject with GDK 3,
and what turbomost itself needs to build.
