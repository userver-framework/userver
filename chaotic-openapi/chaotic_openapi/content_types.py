JSON = 'application/json'
MULTIPART_FORM_DATA = 'multipart/form-data'
FORM_URLENCODED = 'application/x-www-form-urlencoded'
OCTET_STREAM = 'application/octet-stream'


def is_json(content_type: str) -> bool:
    media_type = content_type.partition(';')[0].strip().lower()
    return media_type == JSON or media_type.endswith('+json')
