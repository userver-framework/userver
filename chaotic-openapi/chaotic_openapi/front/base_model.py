import typing

import pydantic

from chaotic.front import base_model

BaseModel = base_model.BaseModel


# Keep in sync with clients::http::ExpectedStatusCodes and http::StatusCode.
_EXPECTED_HTTP_ERROR_CODES = frozenset((
    *range(400, 427),
    428,
    429,
    431,
    444,
    451,
    *range(494, 512),
    520,
    *range(522, 527),
))


class WithExpectedStatusCodes(BaseModel):
    x_expected_status_codes: list[typing.Annotated[int, pydantic.Field(strict=True)]] | None = pydantic.Field(
        default=None,
        validation_alias=pydantic.AliasChoices('x-taxi-expected-status-codes', 'x-usrv-expected-status-codes'),
    )

    @pydantic.field_validator('x_expected_status_codes', mode='before')
    @classmethod
    def validate_expected_status_codes(cls, value):
        if not isinstance(value, list):
            raise ValueError('Expected HTTP status codes must be a list of named HTTP error codes')
        return value

    @pydantic.field_validator('x_expected_status_codes')
    @classmethod
    def validate_supported_status_codes(cls, value):
        if value is not None and any(code not in _EXPECTED_HTTP_ERROR_CODES for code in value):
            raise ValueError('Expected HTTP status codes must be named HTTP error codes (400 or above)')
        return value


class XMiddlewares(pydantic.BaseModel):
    model_config = pydantic.ConfigDict(extra='allow')

    tvm: bool = True

    # TODO: validate field set
