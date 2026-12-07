"""The regions scripts/gen_map_pack.py and scripts/gen_route_pack.py can build.

Each becomes <name>-day.tpk, <name>-night.tpk and <name>-{car,foot,bike}.rpk
in .mapwork/out/. A card can hold several; Maps opens the one whose box holds
where you are (muse_map.c pick_pack). Pick one with --region NAME.

  src      the OpenStreetMap extract in .mapwork/src/ (from Geofabrik)
  bbox     south, west, north, east: tiles z9-15 and the routing graph
  cores    extra zoom 16 over city cores
  view     lat, lon, zoom the pack suggests opening at
  work     cache folder under .mapwork/ (Ontario's predates regions: "work")
"""

REGIONS = {
    'ontario': {
        'title': 'Southern Ontario (London - Kitchener/Waterloo - Toronto)',
        'src': 'ontario-latest.osm.pbf',
        'src_url': 'https://download.geofabrik.de/north-america/canada/ontario-latest.osm.pbf',
        'bbox': (42.85, -81.40, 43.95, -79.10),
        'cores': {
            'toronto': (43.58, -79.64, 43.86, -79.15),
            'kitchener-waterloo': (43.38, -80.62, 43.53, -80.40),
            'london': (42.92, -81.33, 43.05, -81.15),
            'hamilton': (43.20, -79.95, 43.29, -79.75),
        },
        'view': (43.6532, -79.3832, 13),
        'work': 'work',
        'views': [  # previews: name, lat, lon, zoom
            ('toronto', 43.6480, -79.3850, 11), ('toronto', 43.6480, -79.3850, 13), ('toronto', 43.6480, -79.3850, 15),
            ('toronto', 43.6455, -79.3810, 16), ('waterloo', 43.4668, -80.5223, 11), ('waterloo', 43.4668, -80.5223, 15),
        ],
    },
    'bayarea': {
        'title': 'San Francisco Bay Area (Marin - San Francisco - Oakland/Berkeley - San Jose)',
        'src': 'norcal-latest.osm.pbf',
        'src_url': 'https://download.geofabrik.de/north-america/us/california/norcal-latest.osm.pbf',
        'bbox': (37.20, -122.62, 38.02, -121.75),
        'cores': {
            'san-francisco': (37.70, -122.52, 37.82, -122.35),
            'oakland-berkeley': (37.76, -122.31, 37.89, -122.20),
            'palo-alto': (37.40, -122.20, 37.47, -122.10),
            'san-jose': (37.30, -121.93, 37.36, -121.85),
        },
        'view': (37.7749, -122.4194, 13),
        'work': 'work-bayarea',
        'views': [
            ('sf', 37.7793, -122.4193, 11), ('sf', 37.7793, -122.4193, 13), ('sf', 37.7793, -122.4193, 15),
            ('sf', 37.7609, -122.3880, 16), ('oakland', 37.8044, -122.2712, 13), ('oakland', 37.8044, -122.2712, 15),
        ],
    },
}


def region_arg(argv):
    """The --region NAME (or --region=NAME) in argv, removed from it; 'ontario' if none."""
    for i, a in enumerate(argv):
        if a == '--region' and i + 1 < len(argv):
            name = argv[i + 1]
            del argv[i:i + 2]
            return name
        if a.startswith('--region='):
            del argv[i]
            return a.split('=', 1)[1]
    return 'ontario'
