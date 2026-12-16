"""Add firmware rollout control (enable + device allowlist)

Revision ID: c4e8a2b6d019
Revises: b5d7f9a1c3e4
Create Date: 2026-12-16 18:40:00.000000

Активна прошивка більше не означає «роздавати всім». Заливка тепер лише кладе
версію в систему; роздача вмикається окремо і може бути звужена до переліку
читачів (DEVICE_ID), щоб нову версію можна було спершу перевірити на одному.

Наявні записи дістають rollout_enabled=False: після міграції жодна плата нічого
не завантажить, доки роздачу не ввімкнуть руками. Це свідомо — у цьому й суть
вимикача.
"""
from typing import Sequence, Union

from alembic import op
import sqlalchemy as sa


# revision identifiers, used by Alembic.
revision: str = 'c4e8a2b6d019'
down_revision: Union[str, Sequence[str], None] = 'b5d7f9a1c3e4'
branch_labels: Union[str, Sequence[str], None] = None
depends_on: Union[str, Sequence[str], None] = None


def upgrade() -> None:
    """Upgrade schema."""
    op.add_column(
        'firmware',
        sa.Column('rollout_enabled', sa.Boolean(), nullable=False, server_default=sa.false()),
    )
    op.add_column(
        'firmware',
        sa.Column('rollout_devices', sa.String(length=1024), nullable=False, server_default=''),
    )


def downgrade() -> None:
    """Downgrade schema."""
    op.drop_column('firmware', 'rollout_devices')
    op.drop_column('firmware', 'rollout_enabled')
