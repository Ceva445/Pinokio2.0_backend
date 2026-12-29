"""Add settings for the daily WMS report mail

Revision ID: c1f3a5b7d9e2
Revises: a2c4e6f8b1d3
Create Date: 2026-12-29 16:00:00.000000

"""
from typing import Sequence, Union

from alembic import op
import sqlalchemy as sa


# revision identifiers, used by Alembic.
revision: str = 'c1f3a5b7d9e2'
down_revision: Union[str, Sequence[str], None] = 'a2c4e6f8b1d3'
branch_labels: Union[str, Sequence[str], None] = None
depends_on: Union[str, Sequence[str], None] = None


def upgrade() -> None:
    """Upgrade schema.

    Три налаштування щоденного листа зі звітом WMS. У базі, а не в коді,
    бо найчастіша зміна тут — перемкнути отримувачів з групи IT на всіх
    керівників, і заради цього не має бути потреби перезбирати образ.
    """
    op.add_column(
        'system_config',
        sa.Column('wms_report_enabled', sa.Boolean(), nullable=False,
                  server_default=sa.true()),
    )
    op.add_column(
        'system_config',
        sa.Column('wms_report_times', sa.String(), nullable=False,
                  server_default='10:05'),
    )
    op.add_column(
        'system_config',
        sa.Column('wms_report_group', sa.String(), nullable=False,
                  server_default='IT'),
    )


def downgrade() -> None:
    """Downgrade schema."""
    op.drop_column('system_config', 'wms_report_group')
    op.drop_column('system_config', 'wms_report_times')
    op.drop_column('system_config', 'wms_report_enabled')
