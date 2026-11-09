# dcnotes – suunnitelma

`dcnotes` on C17:llä kirjoitettu kevyt muistiinpanotyökalu Linuxille. Se on
Obsidianin ydin päätteessä ilman liitännäisiä: tavallinen kansio Markdown-
tiedostoja, `[[wikilinkit]]`, takaisinviittaukset, tagit, haku ja live-esikatselu.
Se noudattaa dcjsonin mallia: ei riippuvuuksia (vain libc, ei ncursesia),
yksisäikeinen `poll()`-silmukka, erotuspohjainen piirto ja sama Makefile-rakenne.

Kaikki kuusi vaihetta (luku 13) on toteutettu. Mitatut luvut ovat luvussa 12.

## 1. Tavoitteet ja rajaus

| Tavoite | Ratkaisu | Tavoiteluku |
|---|---|---|
| Tiedostot ovat ainoa totuus | Ei tietokantaa eikä pysyvää indeksiä (luku 3) | – |
| Sama kansio toimii Obsidianissa | Sama syntaksi, muuttumattomat tavut (luku 4) | Tallennus ilman muokkausta ei kirjoita mitään |
| Muistiinpano ei katoa | Atominen tallennus, ristiriitojen tunnistus, roskakori (luku 7) | Sähkökatko menettää enintään viime sekunnin |
| Nopea avaus | Indeksointi taustalla viipaleissa | Ensimmäinen ruutu ≈30 ms, 10 000 muistiinpanoa < 0,5 s (mitattu: 36 ms ja 237 ms) |
| Pieni muisti | Sisältöä ei pidetä muistissa | ≈500 B muistiinpanoa kohden + avoimet puskurit (mitattu 20 linkillä ja 22 tagilla: 805 B) |
| Pieni ohjelma | Vain libc, LTO | ≈300 KiB riisuttuna (mitattu: 222 KiB) |
| Toimii SSH:n yli | Vain muuttuneet rivit, OSC 52 -leikepöytä | Merkin kirjoitus ≈ yksi rivi liikennettä (mitattu 120×40-ikkunassa: 298 B) |
| Lepää levossa | Ei ajastimia ilman syytä | `poll(-1)`, kun mikään ei odota |
| Turvallinen | Muistiinpanon tavut eivät ohjaa päätettä eivätkä aja mitään (luku 11) | – |

**Oletus:** dcnotes on päätesovellus (TUI), koska muu dc-perhe on sellainen ja
"ei riippuvuuksia" sulkee GTK:n ja Qt:n pois. Jos graafinen käyttöliittymä on
tarpeen, luvut 3–7 pysyvät ja vain luvut 8–9 vaihtuvat.

| Mukana (Obsidianin ydin) | Korvattu kevyemmällä | Pois |
|---|---|---|
| Vault = kansio `.md`-tiedostoja | Graafi → naapurusto tekstinä ja `--dot`-vienti | Liitännäiset ja niiden API |
| `[[linkki]]`, `[[a\|alias]]`, `[[a#otsikko]]`, `![[upotus]]` | Kuvat → paikkamerkki, avaus `xdg-open`illa | Canvas, Bases, Dataview |
| Takaisinviittaukset, linkittämättömät maininnat | Välilehdet → puskurilista ja historia | Sync, Publish |
| Tagit, frontmatter, aliakset | Muokattavat teemat → dcjsonin teemamoottori | CSS, MathJax, Mermaid, PDF-katselu |
| Pikahaku, komentopaletti, koko vaultin haku | | Vim-tila (ei ensimmäiseen versioon) |
| Live-esikatselu ja lukutila | | |
| Päivän muistiinpano, mallipohjat, jäsennys (outline) | | |
| Nimeäminen linkkien päivityksellä | | |

## 2. Arkkitehtuuri

```
 vault/*.md ── inotify ──┐
      │ read (viipaleissa)│
      ▼                  ▼
 scan.c ──► md.c ──► index.c  muistiinpanot, symbolit, linkit, tagit
              │         │
              │         ├─► switcher.c   pikahaku, [[-täydennys, paletti
              │         └─► panels.c     puu, takaisinviittaukset, tagit, outline
              ▼
 buffer.c ─► layout.c ─► render.c ─► terminal.c
 (aukko-      (rivitys,     (rivi- ja paneelikohtaiset
  puskuri,     piilotus)     tiivisteet, vain muutokset)
  undo)
      │
      └─► save.c ─ fork ─► kirjoitus, fsync, rename
```

Moduulit `dcnotes/src/`-kansiossa. Merkityt kopioidaan dcjsonista samaan tapaan
kuin dcjson kopioi ne dcmonista, koska repossa ei ole yhteistä kirjastoa:

| Moduuli | Alkuperä | Tehtävä |
|---|---|---|
| `terminal.c`, `input.c`, `util.c` | dcjson | Raaka tila, näppäimet, hiiri, bracketed paste |
| `theme.c`, `cli.c`, `clip.c` | dcjson | Teemat, asetustiedosto, OSC 52 |
| `utf8.c` | dcjson, laajennettu | Lisäksi kirjainkoon taitto ja grafeemit (luku 6.4) |
| `md.c` | uusi | Yksi Markdown-jäsennin indeksille ja piirrolle |
| `index.c`, `vault.c` | uusi | Vaultin tila; läpikäynti ja inotify |
| `buffer.c`, `edit.c` | uusi | Teksti, undo, muokkauskomennot |
| `view.c`, `layout.c`, `render.c` | uusi | Näyttöteksti, visuaaliset rivit, paneelit |
| `save.c`, `ops.c` | uusi | Tallennus; nimeäminen, poisto, roskakori |
| `views.c`, `switcher.c`, `panels.c` | uusi | Haku ja listanäkymät, pikahaku, paneelit |
| `main.c`, `nav.c`, `batch.c` | uusi | Silmukka, puskurit ja linkit, komentorivikäyttö |

**Yksi jäsennin kaikkeen.** Indeksoija ja piirto kutsuvat samaa `md.c`:tä. Näin
ruudulla linkiltä näyttävä asia on myös indeksissä linkki, eikä koodilohkon sisällä
oleva `[[x]]` päädy takaisinviittauksiin.

## 3. Indeksi

**Ei pysyvää indeksiä ensimmäisessä versiossa.** Indeksi rakennetaan muistiin joka
käynnistyksessä taustaviipaleissa, jolloin välimuistin mitätöintiä ei tarvitse
ratkaista ollenkaan. Avattu muistiinpano ja tiedostopuu näkyvät heti, ja
puuttuvien linkkien tilaksi näytetään "indeksoidaan". Levyvälimuisti lisätään vain,
jos mittaus osoittaa kylmän käynnistyksen haitaksi.

```c
typedef struct {
    uint32_t target;     /* symboli, ei muistiinpano                      */
    uint32_t off;        /* linkin alku tiedostossa                       */
    uint32_t line;
    uint16_t len;        /* pidempi ei ole linkki                         */
    uint8_t  kind;       /* WIKI, EMBED, MD_LINK, MD_IMAGE                */
    uint8_t  flags;      /* ALIAS, SUBPATH, ...                           */
} link_t;                /* 16 tavua                                      */

typedef struct {
    uint32_t path, name_sym;       /* alueella, vault-suhteellinen        */
    uint64_t mtime_ns, size;
    uint64_t hash;                 /* sisällön tiiviste, ristiriitoihin   */
    link_t  *links;                /* tiedostokohtainen lohko             */
    uint32_t *tags, *aliases;
    uint32_t nlinks, ntags, naliases, nheads, title;
} note_t;
```

* **Linkit osoittavat symboleihin, eivät muistiinpanoihin.** Symboli on
  normalisoitu kohdenimi. Sen selvitys välimuistitetaan, ja `generation`-laskuri
  kasvaa, kun muistiinpanoja lisätään tai poistetaan. Puuttuvan muistiinpanon luonti
  korjaa kaikki siihen osoittavat linkit ilman yhtään indeksin kirjoitusta.
* **Ei käänteistä indeksiä.** Takaisinviittaukset löytyvät käymällä linkit läpi ja
  vertaamalla selvitettyä kohdetta. 10 000 muistiinpanoa ja 200 000 linkkiä on
  noin millisekunnin työ (mitattu 1,4–1,6 ms), ja se tehdään vain, kun avoin
  muistiinpano tai sen linkit muuttuvat ja paneeli on näkyvissä.
  Päivitys on yhden lohkon vaihto: vanha pois, jäsennys, uusi tilalle.
* **Linkin selvitys** on sama kuin Obsidianissa (mitattu, luku 12): tarkka polku
  vaultin juuresta, sitten lyhin ehdokas linkin lähteen kansion alta, sitten lyhin
  ehdokas koko vaultista. Ehdokkaita ovat muistiinpanot, joiden polku loppuu linkin
  tekstiin kokonaisina kansioina. Saman pituisista Obsidian valitsee ajosta toiseen
  eri tavalla, joten dcnotes valitsee aakkosjärjestyksessä. Vertailu ei huomioi
  kirjainkokoa ja käyttää NFC-muotoa. Lähde vaikuttaa vain, jos ehdokkaita on useita:
  muuten tulos on symbolin välimuistissa.
* **Markdown-linkit** `[a](kansio/b.md)` puretaan (`%20`) ja selvitetään kuten
  `[[linkit]]`. Vain `./` ja `../` ovat suhteellisia lähteen kansioon. Juuren ylittävä
  polku jää nimeksi, joka ei johda mihinkään. Ulkoiset osoitteet eivät tule indeksiin.
* **`[[#otsikko]]`** ja **`[[ ]]`** ovat linkkejä muistiinpanoon itseensä, ja kohteen
  ympäriltä poistetaan välilyönnit.
* **Aliakset** näkyvät pikahaussa ja täydennyksessä, ja täydennys kirjoittaa
  `[[Muistiinpano|alias]]`. `[[alias]]` ei selvity, koska Obsidian ei selvitä sitä.
* **Muokattava puskuri** indeksoidaan uudelleen 300 ms tauon jälkeen, joten
  outline ja linkit ovat ajan tasalla ennen tallennusta.

### 3.1 Muutokset levyllä (watch.c)

inotify seuraa jokaista kansiota, ei tiedostoja: `IN_CREATE`, `IN_DELETE`,
`IN_MOVED_FROM/TO`, `IN_CLOSE_WRITE`.

* `IN_Q_OVERFLOW` käynnistää täyden uudelleenläpikäynnin (mtime + koko).
* `ENOSPC` tarkoittaa, että vahtiraja on täynnä. Siirrytään 30 s läpikäyntiin ja
  kerrotaan siitä tilarivillä. Raja voi vanhemmissa järjestelmissä olla vain 8192.
* sshfs ja NFS eivät raportoi etämuutoksia. Paikkaukseksi fokustapahtuma
  (`CSI ?1004h`) tarkistaa vaultin, ja tallennus tarkistaa tiedoston aina itse.
* Omat kirjoitukset tunnistetaan vertaamalla mtimeä ja kokoa tallennuksen
  palauttamiin arvoihin, joten ne eivät laukaise uudelleenlatausta.

## 4. Yhteensopivuus Obsidianin kanssa

**Periaate:** dcnotes muuttaa tiedostosta vain ne tavut, joita käyttäjä muokkaa.
Muokkaamatonta puskuria ei kirjoiteta koskaan.

| Asia | Käsittely |
|---|---|
| CRLF | Säilyy. Uudet rivinvaihdot noudattavat tiedoston vallitsevaa tapaa |
| Virheellinen UTF-8 | Näkyy merkkinä `�`, tavut säilyvät |
| Viimeinen rivinvaihto | Ei lisätä eikä poisteta |
| Frontmatter | Luetaan `tags`, `aliases` ja `[[linkit]]` arvoissa, kuten Obsidian 1.9:stä alkaen. `tag:` ja `tags: a, b` eivät ole tageja, eikä välilyönnin sisältävä arvo. Muu YAML säilyy koskemattomana |
| Kommentit | `%%kommentin%%` teksti piilotetaan, mutta sen linkit ja tagit lasketaan. `<!-- HTML-kommentin -->` sisältöä ei lasketa |
| `.obsidian/` | Ei lueta eikä kirjoiteta |
| `.trash/` | Sama kansio kuin Obsidianin vault-roskakorilla |
| Omat asetukset | `~/.config/dcnotes/config` ja `<vault>/.dcnotes/config` |

**Syntaksi:** CommonMarkin käytännöllinen osajoukko sekä `[[…]]`, `![[…]]`,
`#tagi/ali`, `==korostus==`, `~~yliviivaus~~`, `%%kommentti%%`, `^lohko-id`,
`- [ ]`-tehtävät, `> [!note]`-huomautukset ja taulukot. Täyttä CommonMark-
yhteensopivuutta ei tavoitella. Jäsennys on rivikohtaista yhden tavun lohkotilasta,
ja siitä seuraa kaksi tietoista rajoitusta:

- Rivin sisäiset muotoilut eivät jatku seuraavalle riville.
- Setext-otsikoita (`Otsikko` + `===`) ei tunnisteta, koska se vaatisi seuraavan
  rivin lukemista. `---` on aina vaakaviiva.

Sisennetty koodi tunnistetaan kuten Obsidianissa: tyhjän rivin jälkeen ja listan
ulkopuolella.

Yli 64 KiB:n riveille ei tehdä rivin sisäistä jäsennystä.

**Vaultin tunnistus:** argumentti, `$DCNOTES_VAULT`, ylöspäin haku (`.obsidian` tai
`.dcnotes`), asetuksen `vault =`, muuten virhe. Pistealkuiset kansiot ohitetaan.
Symlinkkejä ei seurata ilman asetusta `follow-symlinks = yes`.

## 5. Editori

**Teksti** on aukkopuskuri, koska muistiinpanot ovat pieniä. Köysi tai piece table
olisi turhaa koodia. Yli `max-note`-rajan (oletus 32 MiB) menevät tiedostot avataan
vain luku -tilassa.

**Rivitaulu** sisältää jokaisen rivin alkusiirtymän ja yhden tavun lohkotilaa
(tavallinen, koodiaita, frontmatter, `%%`-kommentti). Muokkaus merkitsee vanhentuneen
alueen, ja tila lasketaan ennen seuraavaa piirtoa eteenpäin vain, kunnes se täsmää
vanhaan. Koodiaidan avaus on ainoa koko loppua koskeva tapaus.

**Päätteen tila:** toisin kuin dcjsonissa `ISIG` on pois, koska `Ctrl-C` ja `Ctrl-Z`
ovat editorin näppäimiä. Rivin tyhjennys lähetetään ennen sisältöä, koska ilman
autowrapia täyden rivin jälkeinen `CSI K` pyyhkisi viimeisen merkin.

**Undo** on lineaarinen loki `(siirtymä, poistettu, lisätty, kursori)`. Peräkkäinen
kirjoitus yhdistetään, ja yli sekunnin tauko aloittaa uuden askeleen. Liitos ja
linkkien uudelleenkirjoitus ovat yksi askel. Historia elää istunnon ajan.

**Markdown-apu:** listan jatko Enterillä, sisennys Tabilla, tehtävän vaihto,
sulkeiden ja `[[ ]]`-parin täydennys, valinnan muotoilu.

## 6. Näkymä ja piirto

```
┌ Muistio ──────────┬ Projektit/dcnotes.md ─────────────┬ Takaisinviittaukset ┐
│ ▾ Projektit       │ Suunnitelma                       │ ▾ Päivä 2026-11-07  │
│   • dcnotes       │                                   │   …katso [[dcnotes]]│
│   • ahjo          │ Katso myös ahjo ja shttpd.        │ ▾ Ideat             │
│ ▸ Päivät          │                                   │                     │
│ ▾ Tagit           │ ☐ indeksi                         │ Lähtevät            │
│   #c (12)         │ ☑ rajaus                          │   ahjo, shttpd      │
└───────────────────┴───────────────────────────────────┴─────────────────────┘
 ● tallentamatta   rivi 7:3   312 sanaa                  indeksoitu 4 812
```

Vaultissa näyttö on oletuksena jaettu: muistiinpanolista vasemmalla ja teksti sen
vieressä. `Alt-w` kiertää ruudut, ja `Alt-,` ja `Alt-.` säätävät leveyttä. Valinnat
tallentuvat asetuksiin.

Alle 120 sarakkeen ikkunaan mahtuu vain yksi sivupaneeli. Toinen pysyy auki mutta
piilossa ja palaa, kun tilaa on. Alle 80 sarakkeessa käytössä oleva paneeli täyttää
ikkunan. Tekstille jää aina vähintään 40 saraketta. Tekstin leveys on
oletuksena enintään 100 saraketta keskitettynä.

Otsikko- ja tilarivi erotetaan viivoilla, jotka yhtyvät ruutujen erottimiin. Alle 8 rivin
ikkunassa viivat jätetään pois, jotta teksti saa tilan.

Pikahaku ja `[[`-täydennys piirretään koko leveydelle tekstin ja paneelien päälle.

### 6.1 Live-esikatselu

Merkinnät (`**`, `#`, `[[ ]]`, `[](…)`) piilotetaan kaikilta riveiltä paitsi
kursorin riviltä ja valinnan koskemilta riveiltä. `Alt-p` vaihtaa lähdetekstiin.

**Tärkeä yksinkertaistus:** piilotus on rivikohtainen, joten kursori on aina
raakatekstin rivillä. Kursorin ei koskaan tarvitse kulkea piilotetun tekstin läpi.

**Toteutus:** `md.c` antaa jokaiselle lähdetavulle attribuutin, ja `view.c` rakentaa
niistä näyttötekstin sekä kartan näyttötavuista lähdetavuihin. Rivitys ja piirto
käsittelevät vain näyttötekstiä eivätkä tiedä piilotuksesta mitään. Kartan tarvitsevat
vain hiiri ja valinnan korostus. Pystysuora liike käyttää kohderivin raakatekstiä,
koska rivi muuttuu raa'aksi kursorin saapuessa.

**Lukutila** (`Alt-e`) ei kulje editorin rivilogiikan kautta, koska taulukot ja
upotukset tekevät rivejä, joita lähteessä ei ole. Muistiinpano asetellaan kerran
valmiiksi riviluetteloksi, ja vieritys on indeksin siirtoa. Se asetellaan uudelleen
vain, kun teksti, leveys tai vaultin muistiinpanojen joukko muuttuu.

- Frontmatter, koodiaidat ja kommentit eivät näy.
- Taulukot tasataan, ja liian leveät solut katkaistaan merkillä `…`. Yli 500 rivin tai
  32 sarakkeen taulukko näytetään tavallisina riveinä.
- Rivi, jolla on pelkkä `![[upotus]]`, avataan paikalleen, myös `#otsikko` ja `^lohko`.
  Syvyys on enintään 4, ja sykli jää merkiksi.
- Tab valitsee linkin ja Enter seuraa sitä, koska lukutilassa ei ole kursoria.
- Näkyvissä on puskurin teksti, myös tallentamaton.

**Ohje** (`Alt-h`, `F1`) on ohjelmaan käännettyä Markdownia, joka näytetään samalla
asettelulla. F1:n lisäksi tarvitaan `Alt-h`, koska monet päätteet käyttävät F1:n itse.

### 6.2 Vieritys ilman koko dokumentin asettelua

Vierityksen ankkuri on `(looginen rivi, visuaalinen rivi sen sisällä)`. Asettelu
lasketaan vain näkyville riveille, joten suuren tiedoston muokkaus ei maksa
kokonaisuudesta. Vierityspalkki on arvio rivinumeroista.

### 6.3 Piirto

dcjsonin rivitiiviste jaetaan paneelikohtaiseksi: jokaisella paneelin rivillä on
oma FNV-1a-tiiviste ja se piirretään CUP-siirrolla omaan sarakkeeseensa.
Vieritysalueita (`CSI r`) voi käyttää vain, kun editori on koko leveydellä, koska
päätteet eivät yleisesti tue vaakasuuntaisia marginaaleja. Toisin kuin dcjsonissa,
oikea kursori on näkyvissä ja asetetaan ruudun lopuksi.

### 6.4 Unicode

dcjsonin `utf8.c` ei riitä sellaisenaan, koska sen haku taittaa vain ASCII:n.
Lisätään pieni taittotaulu (Latin, kreikka, kyrillinen), jotta `Ä` löytää `ä`:n,
sekä NFD→NFC tavallisille latinalaisille yhdistelmille, koska macOS:ltä tulevissa
tiedostonimissä `ä` voi olla kahtena merkkinä. Kursori liikkuu grafeemeittain:
yhdistävät merkit ja ZWJ-emojit ovat yksi askel.

## 7. Tiedon turvallisuus

Tämä on suunnitelman tärkein luku. Automaattinen tallennus korvaa alkuperäisen
tiedoston, joten virhe tässä tuhoaa käyttäjän dataa.

**Tallennus** käynnistyy 1 s ensimmäisen tallentamattoman muutoksen jälkeen, joten
pitkäkään yhtäjaksoinen kirjoitus ei lykkää sitä. Lisäksi `Ctrl-S`, fokuksen
menetys ja puskurin vaihto tallentavat heti:

1. `fork()`: lapsi saa puskurin copy-on-write-kopiona ilman erillistä kopiointia.
2. Lapsi vertaa tiedostoa odotettuun (mtime, ctime, koko, inode ja eron sattuessa
   tiiviste). Pelkkä `touch` ei siis ole ristiriita.
3. Lapsi: `O_EXCL`-väliaikaistiedosto samaan kansioon, oikeudet ja xattrit, `write`,
   `fsync`, **toinen vertailu heti ennen vaihtoa**, `rename`, kansion `fsync`.
   Uusi tiedosto luodaan `RENAME_NOREPLACE`-lipulla.
4. Silmukka lukee tuloksen putkesta ja kirjaa tiedoston uuden identiteetin. Putken
   sulkeutuminen ilman tulosta tarkoittaa, että lapsi kaatui.

**Miksi fork eikä säie:** `fsync` voi kestää kymmeniä millisekunteja eikä sitä voi
pilkkoa viipaleisiin, joten sitä ei voi tehdä kirjoituksen lomassa. Fork antaa
muuttumattoman tilannekuvan ilman lukkoja, ja lapsen kaatuminen on vain epäonnistunut
tallennus. Kerrallaan ajetaan yksi lapsi, ja uusi muutos odottaa sen valmistumista.

| Tilanne | Toiminta |
|---|---|
| Tiedosto muuttui, puskuri puhdas | Lataa uudelleen hiljaa, säilytä kursori |
| Tiedosto muuttui, puskurissa muutoksia | Automaattitallennus pysähtyy. Valinta: lataa levyltä, pidä omani, tallenna kopioksi `nimi (ristiriita 2026-11-08 2215).md`. `d` näyttää erot ennen valintaa |
| Tiedosto poistettu, puskuri auki | Puskuri säilyy, tilarivi kertoo, tallennus luo tiedoston vain pyynnöstä |
| Tallennus epäonnistuu (täysi levy, oikeudet) | Puskuri pysyy likaisena, näkyvä virhe, poistuminen vaatii vahvistuksen |
| Symlinkki | Kirjoitetaan kohteeseen, linkki säilyy |
| `st_nlink > 1` tai kansioon ei voi kirjoittaa | `rename` ei käy, joten kirjoitetaan paikalleen. Ei atomista, ja vaatii onnistuneen sessiokopion |
| Tiedostoon ei ole kirjoitusoikeutta | Avataan vain luku -tilassa, koska `rename` korvaisi sen silti |
| SIGTERM, SIGHUP tai pääte katoaa | Tallennetaan. Ristiriitatilassa teksti menee kopioon |

**Sessiokopio:** ennen tiedoston ensimmäistä tallennusta istunnossa alkuperäinen
kopioidaan kansioon `$XDG_STATE_HOME/dcnotes/backup/<vault-tiiviste>/`. Kopiot
siivotaan 7 päivän jälkeen. Tämä on kevyt vastine Obsidianin tiedostopalautukselle.

**Jäljelle jäävä riski:** tarkistuksen ja `rename`:n välissä on lyhyt ikkuna, jossa
toisen ohjelman kirjoitus voi jäädä alle. POSIX ei tarjoa vertaa-ja-vaihda-operaatiota
tiedostoille. Sessiokopio ei kata tätä tapausta. Lukkotiedostoa ei käytetä, koska
Obsidian tai toinen editori ei noudattaisi sitä.

### 7.1 Nimeäminen

1. Tallenna avoimet muistiinpanot, jäsennä jokainen lähde uudelleen ja näytä esikatselu:
   "päivitä 14 linkkiä 9 tiedostossa". Koodilohkot jäävät näin koskematta, ja alias ja
   `#otsikko` säilyvät.
2. Kirjoita lähteet yksitellen samalla tallennuksella kuin muokatessa (ristiriidan
   tarkistus, varmuuskopio, atominen vaihto). Avoimet puskurit muokataan undo-askeleena.
3. Nimeä tiedosto viimeisenä. Avoin muistiinpano seuraa tiedostoaan.

Linkit kirjoitetaan kuten Obsidian kirjoittaa ne (mitattu, luku 12): lyhimmällä nimellä,
joka vie muistiinpanoon lähteestä katsoen. `.md` poistuu wikilinkeistä ja on aina
Markdown-linkeissä, suhteellinen polku muuttuu nimeksi, ja välilyönnit koodataan
muodossa `%20`, mutta tasapainossa olevia sulkeita ei koodata.

Usean tiedoston muutos ei ole atominen. Jokainen tiedosto on aina ehjä, ja päivittämättä
jääneet tiedostot listataan. Loput näkyvät rikkinäisinä linkkeinä.

**Poisto** siirtää tiedoston `.trash/`-kansioon vahvistuksen jälkeen ja sulkee puskurin,
jotta mikään ei tallenna sitä takaisin. Saman niminen saa perään numeron.

## 8. Haku ja navigointi

* **Pikahaku ja `[[`-täydennys** käyttävät samaa sumeaa osajonovertailua
  sanarajabonuksilla nimiin, polkuihin ja aliaksiin. Työ on muistissa.
* **Koko vaultin haku** on taustatyö: tiedostot luetaan uudelleen käytettävään
  puskuriin, ja `memmem` tai kirjainkoon taittava haku ajetaan viipaleissa. Osumat
  ilmestyvät sitä mukaa, ja uusi näppäily peruu työn. Nimi-, otsikko- ja
  tagiosumat tulevat heti indeksistä ja ovat listan alussa.
* **Muistiinpanon haku** (`Ctrl-F`) korostaa osumat ja näyttää niiden määrän. Molemmat
  haut ohittavat kirjainkoon ja koostemuodon: `Ä`, `ä` ja hajotettu `ä` ovat sama.
* **Haussa on yksi polku eikä käänteistä indeksiä.** Muisti pysyy pienenä, ja
  10 000 tiedostoa (35 MiB) kesti mitattuna 51 ms välimuistista. Jos se ei riitä, lisätään
  muistiinpanokohtainen trigrammi-Bloom-suodin (luku 13).
* **Suodattimet:** `tag:`, `path:`, `file:`, `line:` ja lainausmerkit. Regexiä ei ole
  ensimmäisessä versiossa.
* **Linkittämättömät maininnat** käyttävät samaa taustatyötä nimellä ja aliaksilla.
* **Naapurusto** (`Alt-g`): syvyys 1–2 tekstipuuna ← saapuvat, → lähtevät. Voimiin
  perustuva graafi on päätteen resoluutiolla hyödytön, joten se jää `graph --dot`
  -viennille Graphvizia varten.
* **Muut näkymät:** orvot, rikkinäiset linkit, tagit, outline ja tehtävät.
* **Listanäkymä.** Haku, tagit, outline, naapurusto ja komentopaletti käyttävät samaa
  koko ikkunan listaa, jonka voi suodattaa kirjoittamalla. Ne eivät ole paneelien
  osioita, koska pieneen paneeliin mahtuisi vain vähän ja näppäimet pitäisi miettiä
  jokaiselle erikseen.

## 9. Näppäimet

Päätteessä `Ctrl-Shift-kirjain` ei erotu `Ctrl-kirjain`-yhdistelmästä, ja `Ctrl-M`,
`Ctrl-I`, `Ctrl-H` ja `Ctrl-[` ovat Enter, Tab, askelpalautin ja Esc. `Ctrl-B` on
tmuxin etuliite. Siksi kartta poikkeaa Obsidianista. Kaikki on muutettavissa
asetuksissa, ja komentopaletti löytää kaiken.

| Näppäin | Toiminto | Näppäin | Toiminto |
|---|---|---|---|
| `Ctrl-O` | Pikahaku | `Alt-f` | Haku vaultista |
| `Ctrl-P` | Komentopaletti | `Ctrl-F` | Haku muistiinpanosta |
| `Ctrl-N` | Uusi muistiinpano | `Alt-d` | Päivän muistiinpano |
| `Ctrl-]` tai `Alt-Enter` | Seuraa linkkiä | `Alt-←` `Alt-→` | Historia |
| `Alt-b` | Oikea paneeli | `Alt-t` | Vasen paneeli |
| `Alt-g` | Naapurusto | `Alt-e` | Lukutila |
| `Alt-i` `Alt-m` | Kursiivi, lihavointi | `Alt-x` | Tehtävän vaihto |
| `Ctrl-Z` `Ctrl-Y` | Undo, redo | `Ctrl-Q` | Lopeta |
| `Alt-p` | Esikatselu / lähdeteksti | `Ctrl-S` | Tallenna heti |
| `Alt-o` | Outline | `Alt-r` | Nimeä |
| `Alt-w` | Seuraava ruutu | `Alt-,` `Alt-.` | Ruudun leveys |
| `Alt-h`, `F1` | Ohje | | |

Leikepöytä kirjoittaa OSC 52:lla (dcjsonin `clip.c`). Liittäminen tulee päätteen
bracketed pastena ja on yksi undo-askel. OSC 52:n lukua ei käytetä, koska useimmat
päätteet estävät sen, joten `Ctrl-V` liittää vain sisäisen leikepöydän.

## 10. Silmukka ja komentorivi

`poll()` kuuntelee `signalfd`:tä, näppäimistöä, inotifya ja tallennuslapsen putkea.
Aikakatkaisu on 0, kun indeksointi tai haku on kesken (viipale ≤ 8 ms kuten
dcjsonissa), muuten seuraava ajastin (tallennus, indeksi, tilaviesti).

**Tiedostettu rajoitus:** yksisäikeinen luku jumittaa käyttöliittymän hitaalla
verkkolevyllä. Viipaleet auttavat, mutta yksittäinen `open()` ei ole keskeytettävissä.

Eräkäyttö on tarkoitettu skripteille ja jakaa saman indeksin:

```
dcnotes [vault] [muistiinpano]
dcnotes new "Otsikko" | daily
dcnotes rename muistiinpano "Uusi nimi"
dcnotes search "kysely"  [--json]
dcnotes backlinks muistiinpano  [--json]
dcnotes tags | orphans | broken  [--json]
dcnotes graph --dot
dcnotes check                      # rikkinäiset linkit ja kaksoisnimet, exit-koodi
```

Vault tulee valinnasta `--vault DIR`, muuttujasta `$DCNOTES_VAULT` tai ylöspäin
hakemalla. Samanniminen tiedosto voittaa komennon, joten `./tags` avaa aina tiedoston.
Tuloste voi päätyä päätteeseen, joten ohjausmerkit eivät pääse siihen, ja JSON:ssa ne
koodataan.

**Päivän muistiinpano ja mallit:** `daily-folder`, `daily-format` (strftime),
`template`. Muuttujat `{{title}}`, `{{date}}`, `{{time}}` ja `{{date:YYYY-MM-DD}}`.
Malli on pelkkää tekstikorvausta, eikä siinä ole skriptejä.

## 11. Uhkamalli

Muistiinpano voi olla ladattu verkosta tai jaettu toiselta. Sen sisältö on
epäluotettavaa.

| Uhka | Suoja |
|---|---|
| Päätteen ohjaussekvenssit | dcjsonin sääntö: vain tulostettava UTF-8, muu näkyy `�`-merkkinä; koskee myös tiedostonimiä |
| Polun karkaaminen `[a](../../etc/passwd)` | Polku normalisoidaan, ja juuren ylittävä linkki hylätään. Tiedostot luetaan `openat2(RESOLVE_BENEATH \| RESOLVE_NO_SYMLINKS)`-kutsulla. Muokattavaksi avatessa tämä on tarkistus ennen avausta, joten vaultiin kirjoitusoikeuden omaava voi ehtiä väliin |
| Uusi muistiinpano vihamielisellä nimellä | `..`, piste-alkuiset osat, ohjausmerkit, `\` ja `:` hylätään |
| Symlinkki vaultin ulkopuolelle | Ei seurata ilman asetusta |
| Linkki, joka ajaa jotain | `xdg-open` vain vahvistuksen jälkeen, koko osoite näkyvissä, argv ilman kuorta, vain `http`, `https`, `mailto` ja vaultin liitteet |
| Jäsennysbomba | Rajat: rivin pituus, sisäkkäisyys, upotussyvyys 4, syklintunnistus; `md.c` on lineaarinen |
| Valtava tiedosto | `max-note`, indeksoija ohittaa rajan ylittävät sisällöt |
| Vierailta kirjoittajilta tuleva YAML | Vain muutama muoto luetaan, ei yleistä YAML-jäsennintä |
| Vaultin mukana tuleva asetustiedosto | `<vault>/.dcnotes/config` voi asettaa vain päivän muistiinpanon ja mallien sijainnin. Esimerkiksi `copy-command` ohitetaan, koska se ajaisi komennon |

## 12. Testaus

| Testi | Mitä se todistaa |
|---|---|
| Avaa ja sulje ilman muokkausta | Tiedoston mtime ja tavut eivät muutu |
| Muokkaus + undo kaikkiin askeliin | Tavut ovat samat kuin alussa, myös CRLF ja virheellinen UTF-8 |
| Satunnaiset muokkaukset naiivia mallia vasten | `buffer.c`, rivitaulu ja lohkotilat ovat oikein |
| **Kaaostesti: `kill -9` tallennuslapselle joka vaiheessa** | Tiedosto on aina joko vanha tai uusi kokonaisena |
| Vikainjektio: `ENOSPC`, `EACCES`, `EIO` | Puskuri säilyy, virhe näkyy |
| Ristiriitaskenaariot | Ulkoinen kirjoitus ei koskaan jää hiljaa alle |
| **Nimeäminen oikeaa Obsidiania vasten** (`tests/compat`) | Samat viisi nimeämistä samassa vaultissa molemmilla ohjelmilla. Tulos: 15 tiedostoa tavulleen samat |
| Nimeämisen viat | Yhden lähteen kirjoitussuojaus, `ENOSPC` tai lapsen kaatuminen: tiedostot pysyvät ehjinä ja epäonnistuneet listataan |
| **Vertailu oikeaan Obsidianiin** (`tests/compat`) | 75 tiedoston hankala vault avataan oikeassa Obsidianissa erillisellä profiililla, ja sen `metadataCache` verrataan dcnotesin `--dump-links`-tulosteeseen. Tulos: 49 + 26 linkkiä ja 40 tagia, 0 eroa (Obsidian asennettuna Windowsille) |
| VT-emulaattori dcjsonista | Osittaiset piirrot vastaavat täyttä piirtoa, vihamielinen syöte on harmiton |
| Fuzzerit (`make fuzz`): `md.c`, frontmatter, `input.c`, koko editoriputki | Ei kaatumisia ASan- ja UBSan-ajoissa. Lisäksi invariantit: piilotus ei riko UTF-8:aa, kartta on järjestyksessä, `md_next_state` vastaa `md_parse`a |
| Lohkotilat satunnaisilla muokkauksilla | Inkrementaalinen tulos on sama kuin laskettuna alusta |
| Patologiset rivit raja-arvolla | Jäsennys pysyy lineaarisena (mitattu pahin 64 KiB: alle 3 ms sanitizereilla) |
| inotify-ylivuoto ja massamuutokset (`git checkout`) | Indeksi päätyy oikeaan tilaan |
| Lukutila | Taulukot tasan myös leveillä merkeillä, syklit ja syvät upotukset päättyvät, kirjoitus ei pääse muistiinpanoon |
| `make bench` | Alla olevat luvut oikeasta ohjelmasta pseudopäätteessä |

### Mitattu

10 000 muistiinpanoa, 35 MiB, 20 linkkiä ja 22 tagia kussakin, tiedostot välimuistissa.
i5-10400F, WSL2, ext4, `make bench`. Ikkuna 120×40.

| Mitta | Tulos | Tavoite |
|---|---|---|
| Ensimmäinen ruutu vaultissa | 36 ms | ≈30 ms |
| Koko vaultin indeksointi | 237 ms | < 500 ms |
| Uudelleenkäynti, ei muutoksia | 14 ms | – |
| Muisti | 805 B muistiinpanoa kohden | ≈500 B, ylittyi |
| Ohjelman koko | 222 KiB | ≈300 KiB |
| Näppäimestä ruudulle (sis. päätteen) | 0,3–0,8 ms, pahin 1,9 ms | – |
| Kirjain SSH:n yli | 298 B | ≈ yksi rivi |
| Nuolinäppäin SSH:n yli | 178 B | – |
| Takaisinviittaukset | 1,5 ms | ≈ 1 ms |
| Pikahaku | 1,2 ms | – |
| Haku koko vaultista | 51 ms | < 300 ms |
| Haku tagilla | 0,8 ms | – |
| Tallennuksen fork | 0,17 ms (10 MiB RSS) | < 1 ms |
| Tallennus kokonaan, `fsync` mukana | 0,5 ms | – |
| Lepotilan heräämiset | 0 | 0 |

Muisti ylittyi tavoitteesta, koska testin muistiinpanoissa on paljon linkkejä ja tageja.
Kylmää levyä ja hidasta verkkolevyä ei ole mitattu.

## 13. Toteutusjärjestys

Rivimäärät ovat karkeita arvioita.

| Vaihe | Sisältö | Rivit | Valmis, kun |
|---|---|---|---|
| 1 ✓ | Kopioitu pohja, `buffer`, `edit`, `save`, `doc`, raakateksti-editori | 2 500 | Kaaos- ja tavutestit läpi |
| 2 ✓ | `md.c`, `view`, `layout`, live-esikatselu | 1 800 | Fuzzerit puhtaita, muistiinpano näyttää oikealta |
| 3 ✓ | `vault`, `index`, `nav`, pikahaku, linkit, takaisinviittaukset, paneelit | 2 000 | Käyttökelpoinen arkikäyttöön |
| 4 ✓ | Haku (muistiinpano ja vault, kirjainkoon taitto), tagit, outline, naapurusto, päivän muistiinpano, mallit, komentopaletti | 1 200 | Obsidian-vertailu läpi |
| 5 ✓ | Nimeäminen, poisto, ristiriitanäkymä, eräkäyttö | 1 000 | Nimeämiskorpus läpi |
| 6 ✓ | Lukutila, taulukot, upotukset, teemat, mittaukset | 800 | Tulokset kirjattu tähän tiedostoon |

Tallennus tulee vaiheessa 1 tarkoituksella: kaikki myöhempi käyttö nojaa siihen.

**Myöhemmin mahdollista:** riippuva sisennys rivittyville listoille, `follow-symlinks`, roskakorista palauttaminen, levyvälimuisti indeksille, trigrammi-Bloom hakuun,
otsikoiden taitto, jaettu näkymä, Vim-tila, kitty- tai sixel-kuvat, Landlock
(vaatii erillisen auki pidettävän apuprosessin `xdg-open`ille, koska rajoitus periytyy).

## 14. Riskit

- **Linkkien selvitys:** Obsidianin sääntöä ei ole dokumentoitu, vaan se on päätelty
  sen omasta välimuistista. Säännöt voivat muuttua Obsidianin mukana, joten
  `tests/compat` kannattaa ajaa uudelleen uusilla versioilla. Saman pituisissa
  kaksoisnimissä ohjelmat voivat valita eri tiedoston, koska Obsidianin oma valinta
  vaihtelee ajosta toiseen. Vertailussa ei ole ollut aliaksia, koska Obsidianin
  välimuistista ei näe, miten pikahaku niitä käyttää.
- **Emojien leveys:** päätteet laskevat ZWJ-yhdistelmät eri tavoin, joten kursori voi
  näyttää siirtyvän väärin yksittäisillä riveillä. Oma leveystaulu ei poista tätä.
- **Sähkökatkoa ei ole testattu.** Kaaostestit tappavat prosessin joka vaiheessa, mutta
  `fsync`-järjestyksen kestävyys oikeassa virtakatkossa on päätelty, ei mitattu.
- **Erittäin pitkä rivi:** asettelu käy näkyvän rivin läpi jokaisessa ruudussa. Mitattuna
  8 MiB:n rivi vie 65–95 ms ruutua kohden. Tavallisissa muistiinpanoissa rivit ovat
  lyhyitä, joten tätä ei ole optimoitu.
- **Fork suuressa vaultissa:** sivutaulujen kopiointi kasvaa muistin mukana. 10 000
  muistiinpanolla (10 MiB RSS) fork vie 0,17 ms, joten tämä ei ole ongelma vielä
  kymmenkertaisellakaan koolla.
- **Editori on iso osa koodia.** Bugit siinä tuhoavat dataa, toisin kuin katselimissa
  kuten dcjson. Siksi tallennus, undo ja satunnaistestit ovat ensimmäisessä vaiheessa.
- **Nimi:** "Obsidian" jätetään pois tuotteen nimestä ja markkinoinnista, ja
  yhteensopivuus mainitaan vain kuvailevasti.
